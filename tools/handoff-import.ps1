# Import an ios-mondrian handoff bundle on the Windows host.
#
#   powershell -ExecutionPolicy Bypass -File .\handoff-import.ps1
#   powershell ... -File .\handoff-import.ps1 -Bundle D:\handoff -Repo D:\src\ios-mondrian
#
# The bundle is the directory tools/handoff-export.sh produced (next to this
# script, which the exporter copies into it). In order:
#
#   1. verify every file against manifest.sha256;
#   2. refuse a dirty checkout (no reset, no clean, no stash: the work hidden
#      by those is not recoverable);
#   3. fetch the git bundle and check out the exported branch, refusing to
#      rewind a branch that has local commits the bundle does not have;
#   4. re-apply repo/uncommitted.patch;
#   5. import the OpenCode session (skip with -SkipSession);
#   6. copy artifacts/ and host-scripts/ to <repo>\out\handoff;
#   7. run the WSL checks (skip with -SkipChecks).
#
# git runs on Windows here because that is where the credentials are; the WSL
# git cannot read them. The WSL step only reads the checkout and runs the
# repository gate.

[CmdletBinding()]
param(
    [string]$Bundle = $PSScriptRoot,
    [string]$Repo = (Join-Path $HOME "Documents\GitHub\ios-mondrian"),
    [switch]$SkipSession,
    [switch]$SkipChecks
)

$ErrorActionPreference = "Stop"
# git and opencode write progress to stderr; do not turn that into a terminating
# error on the PowerShell versions that opt into native-command error handling.
if (Get-Variable PSNativeCommandUseErrorActionPreference -ErrorAction SilentlyContinue) {
    $PSNativeCommandUseErrorActionPreference = $false
}

function Say([string]$Message) { Write-Host "== $Message" }
function Die([string]$Message) { Write-Host "error: $Message"; exit 1 }

if (-not (Test-Path -LiteralPath $Bundle)) { Die "bundle not found: $Bundle" }
if (-not (Test-Path -LiteralPath (Join-Path $Repo ".git"))) {
    Die "no git checkout at $Repo (pass -Repo <path>)"
}
if (-not (Get-Command git -ErrorAction SilentlyContinue)) { Die "git is not on PATH" }

# ---------------------------------------------------------------- 1. manifest
$manifest = Join-Path $Bundle "manifest.sha256"
if (-not (Test-Path -LiteralPath $manifest)) { Die "manifest.sha256 missing: not a handoff bundle" }

Say "verifying $(Split-Path -Leaf $Bundle)"
$bad = New-Object System.Collections.Generic.List[string]
foreach ($line in Get-Content -LiteralPath $manifest) {
    if ($line -match '^([0-9a-fA-F]{64})\s+\*?(.+)$') {
        $want = $Matches[1].ToLowerInvariant()
        $rel = $Matches[2].Trim()
        if ($rel.StartsWith("./")) { $rel = $rel.Substring(2) }
        $path = Join-Path $Bundle $rel
        if (-not (Test-Path -LiteralPath $path)) {
            $bad.Add("missing  $rel")
            continue
        }
        $got = (Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash.ToLowerInvariant()
        if ($got -ne $want) { $bad.Add("mismatch $rel") }
    }
}
if ($bad.Count -gt 0) {
    $bad | ForEach-Object { Write-Host "   $_" }
    Die "the bundle is incomplete or was modified; copy it again"
}

# ------------------------------------------------------------ 2. preconditions
Say "repository: $Repo"
$dirty = & git -C $Repo status --porcelain
if ($LASTEXITCODE -ne 0) { Die "git status failed in $Repo" }
if ($dirty) {
    $dirty | ForEach-Object { Write-Host "   $_" }
    Die "the checkout is dirty; commit or stash that work, then run this again"
}

# The kernel series is applied by POSIX shells and git apply on Linux: a CRLF
# working tree breaks both. This is a per-repository setting, not a global one.
& git -C $Repo config core.autocrlf false

$branch = (Get-Content -LiteralPath (Join-Path $Bundle "repo\branch.txt") -Raw).Trim()
$head = (Get-Content -LiteralPath (Join-Path $Bundle "repo\head.txt") -Raw).Trim()
Say "branch $branch at $head"

# ------------------------------------------------------------------ 3. bundle
$bundleFile = Join-Path $Bundle "repo\ios-mondrian.bundle"
if (-not (Test-Path -LiteralPath $bundleFile)) { Die "repo/ios-mondrian.bundle missing" }

Say "fetching the bundle"
& git -C $Repo fetch --force --tags $bundleFile "refs/heads/*:refs/remotes/handoff/*"
if ($LASTEXITCODE -ne 0) { Die "git fetch from the bundle failed" }

$target = (& git -C $Repo rev-parse --verify --quiet "refs/remotes/handoff/$branch")
if ($LASTEXITCODE -ne 0 -or -not $target) { Die "the bundle has no branch $branch" }
$target = $target.Trim()

$local = (& git -C $Repo rev-parse --verify --quiet "refs/heads/$branch")
if ($LASTEXITCODE -eq 0 -and $local) {
    $local = $local.Trim()
    if ($local -ne $target) {
        & git -C $Repo merge-base --is-ancestor $local $target
        if ($LASTEXITCODE -ne 0) {
            Die "local branch $branch has commits the bundle does not ($local); move that work to a feature branch first"
        }
        Say "fast-forwarding $branch $local -> $target"
        & git -C $Repo checkout -B $branch $target
        if ($LASTEXITCODE -ne 0) { Die "checkout failed" }
    } else {
        & git -C $Repo checkout $branch
        if ($LASTEXITCODE -ne 0) { Die "checkout failed" }
    }
} else {
    & git -C $Repo checkout -b $branch $target
    if ($LASTEXITCODE -ne 0) { Die "checkout failed" }
}

# ------------------------------------------------- 4. uncommitted working tree
$patch = Join-Path $Bundle "repo\uncommitted.patch"
if ((Test-Path -LiteralPath $patch) -and ((Get-Item -LiteralPath $patch).Length -gt 0)) {
    # git apply matches context byte for byte: a CRLF copy of a file the patch
    # touches fails even though the content is the same. Report it instead of
    # rewriting the owner's files.
    $patched = Select-String -LiteralPath $patch -Pattern '^\+\+\+ b/(.+)$' |
        ForEach-Object { $_.Matches[0].Groups[1].Value } | Select-Object -Unique
    foreach ($rel in $patched) {
        $abs = Join-Path $Repo ($rel -replace '/', '\')
        if ((Test-Path -LiteralPath $abs) -and
            ([IO.File]::ReadAllText($abs).Contains("`r`n"))) {
            Die "$rel has CRLF; set core.autocrlf=false and re-checkout it before importing"
        }
    }
    Say "re-applying the uncommitted patch"
    & git -C $Repo apply --check --whitespace=nowarn $patch
    if ($LASTEXITCODE -ne 0) {
        Die "uncommitted.patch does not apply; the checkout is not at $head (see repo/state.txt)"
    }
    & git -C $Repo apply --whitespace=nowarn $patch
    if ($LASTEXITCODE -ne 0) { Die "git apply failed" }
} else {
    Say "the bundle carries no uncommitted patch"
}

$untracked = Join-Path $Bundle "repo\untracked.tar.gz"
if (Test-Path -LiteralPath $untracked) {
    Say "extracting untracked files"
    & tar -C $Repo -xzf $untracked
    if ($LASTEXITCODE -ne 0) { Die "untracked.tar.gz did not extract" }
}

# --------------------------------------------------------------- 5. session
if (-not $SkipSession) {
    $sessionFile = Get-ChildItem -LiteralPath (Join-Path $Bundle "session") -Filter "*.json" `
        -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($sessionFile) {
        if (-not (Get-Command opencode -ErrorAction SilentlyContinue)) {
            Die "opencode is not on PATH; install it or rerun with -SkipSession"
        }
        $idFile = Join-Path $Bundle "session\id.txt"
        $sessionId = if (Test-Path -LiteralPath $idFile) {
            (Get-Content -LiteralPath $idFile -Raw).Trim()
        } else { "" }

        # A second run must not fail with UNIQUE constraint (message ids are
        # database keys), and a half-imported session must not be mistaken for
        # a complete one.
        $exists = $false
        if ($sessionId) {
            Push-Location $Repo
            try {
                $listJson = & opencode session list --format json -n 1000 2>$null
                if ($LASTEXITCODE -eq 0 -and $listJson) {
                    $sessions = $listJson | ConvertFrom-Json
                    $exists = [bool]($sessions | Where-Object { $_.id -eq $sessionId })
                }
            } catch { } finally { Pop-Location }
        }
        if ($exists) {
            Write-Warning "session $sessionId is already imported; delete it with 'opencode session delete $sessionId' and run this again if it is incomplete"
        } else {
            Say "importing OpenCode session $($sessionFile.BaseName)"
            $importLog = & opencode session import $sessionFile.FullName --directory $Repo 2>&1
            $importLog | Write-Host
            if ($LASTEXITCODE -ne 0) {
                if (($importLog | Out-String) -match 'already exists') {
                    Write-Warning "the session already exists; nothing was imported"
                } else {
                    Die "opencode session import failed"
                }
            }
        }
    } else {
        Say "no session in the bundle"
    }
}

# ------------------------------------------------------------- 6. artifacts
$artifactSrc = Join-Path $Bundle "artifacts"
if (Test-Path -LiteralPath $artifactSrc) {
    $dst = Join-Path $Repo "out\handoff"
    New-Item -ItemType Directory -Force -Path $dst | Out-Null
    Say "artifacts -> $dst"
    Get-ChildItem -LiteralPath $artifactSrc -File | Copy-Item -Destination $dst -Force
}
$scriptSrc = Join-Path $Bundle "host-scripts"
if (Test-Path -LiteralPath $scriptSrc) {
    $dst = Join-Path $Repo "out\handoff"
    New-Item -ItemType Directory -Force -Path $dst | Out-Null
    Get-ChildItem -LiteralPath $scriptSrc -File -ErrorAction SilentlyContinue |
        Copy-Item -Destination $dst -Force
}

# --------------------------------------------------------------- 7. WSL gate
if (-not $SkipChecks) {
    $wsl = Get-Command wsl -ErrorAction SilentlyContinue
    if ($wsl) {
        $verify = Join-Path $Bundle "handoff-wsl-verify.sh"
        if (Test-Path -LiteralPath $verify) {
            $wslRepo = (& wsl -e wslpath -a $Repo 2>$null)
            $wslVerify = (& wsl -e wslpath -a $verify 2>$null)
            if ($LASTEXITCODE -eq 0 -and $wslRepo -and $wslVerify) {
                Say "WSL checks"
                & wsl -e bash $wslVerify.Trim() $wslRepo.Trim()
                if ($LASTEXITCODE -ne 0) {
                    Write-Warning "the WSL checks failed; fix them before building"
                }
            } else {
                Write-Warning "could not map $Repo into WSL; run handoff-wsl-verify.sh by hand"
            }
        }
    } else {
        Write-Warning "wsl is not installed; the kernel build needs it (docs/BUILD_LINUX.md)"
    }
}

Say "done"
Write-Host @"

Repository : $Repo
Branch     : $branch
Commit     : $head
Artifacts  : $Repo\out\handoff
Session    : imported (opencode session list)

Next (WSL, from the repository):
  sudo tools/wsl/apt-deps.sh              # once
  tools/wsl/bootstrap-toolchain.sh        # once, ~10 min
  tools/wsl/bootstrap-ios-toolchain.sh    # once, ~15 min
  tools/wsl/build-kernel.sh               # ~15 min

Phone over USB: usbipd list / usbipd attach --wsl --busid <id>
"@
