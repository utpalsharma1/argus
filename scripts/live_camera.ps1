# ---------------------------------------------------------------------------
# live_camera.ps1 — turn this laptop's webcam into a network camera for Argus.
#
# WHY NOT JUST OPEN THE WEBCAM FROM WSL?
#
# WSL2 runs its own Linux kernel, and that kernel does not include the USB
# video driver (uvcvideo). You can forward the USB device in with usbipd-win,
# but without the driver Linux still cannot make sense of it, and you would
# also lose the camera in Windows while it was attached.
#
# So instead we do what an actual IP camera does: encode the video and push it
# over the network. Argus then connects to it exactly the way it would connect
# to a real CCTV camera on a real site. Nothing special-cases "webcam" anywhere
# in the codebase — it is just another stream URL.
#
# That is not a workaround, it is a more honest test.
#
# USAGE
#     powershell -ExecutionPolicy Bypass -File live_camera.ps1
#
# Leave it running, and start Argus in WSL in another window. Ctrl-C to stop.
# ---------------------------------------------------------------------------

param(
    [int]    $Port     = 5000,
    [int]    $Width    = 1280,
    [int]    $Height   = 720,
    [int]    $Fps      = 30,
    [string] $Device   = "",
    [int]    $Bitrate  = 2000,

    # Webcams expose different modes per pixel format, and the fast ones are
    # usually only available as MJPEG. This one, for instance, does 1280x720 at
    # 30 fps over MJPEG but only 10 fps as raw YUV — asking for raw 720p30
    # fails outright with "Could not set video options".
    #
    # See what yours supports with:
    #   ffmpeg -f dshow -list_options true -i video="YOUR CAMERA NAME"
    [string] $InputCodec = "mjpeg",

    # Explicit path to ffmpeg.exe, if it lives somewhere unusual.
    [string] $FfmpegPath = ""
)

# NOT "Stop". ffmpeg writes ordinary informational output to stderr, and in
# Windows PowerShell 5.1 stderr from a native executable becomes an ErrorRecord.
# With ErrorActionPreference = Stop, ffmpeg merely describing itself becomes a
# fatal script error. Every stderr-producing call below is handled explicitly.
$ErrorActionPreference = "Continue"

function Info($msg) { Write-Host "==> $msg" -ForegroundColor Cyan }
function Warn($msg) { Write-Host "warn: $msg" -ForegroundColor Yellow }
function Bad ($msg) { Write-Host "error: $msg" -ForegroundColor Red }

# ---------------------------------------------------------------------------
# Locate ffmpeg
# ---------------------------------------------------------------------------
# A terminal inherits its PATH when it starts, so any window that was already
# open when ffmpeg was installed will not see it. Rather than telling you to
# restart your editor, look in the places it actually gets installed.
function Find-Ffmpeg {
    # 0. Explicitly told where it is.
    if ($FfmpegPath -and (Test-Path $FfmpegPath)) { return $FfmpegPath }

    # 1. Already on PATH — the normal case.
    $cmd = (Get-Command ffmpeg -ErrorAction SilentlyContinue).Source
    if ($cmd) { return $cmd }

    # 2. Re-read PATH from the registry. This picks up an install that happened
    #    after this terminal was opened, without needing a restart.
    $machine = [System.Environment]::GetEnvironmentVariable("Path", "Machine")
    $user    = [System.Environment]::GetEnvironmentVariable("Path", "User")
    $env:Path = "$machine;$user"

    $cmd = (Get-Command ffmpeg -ErrorAction SilentlyContinue).Source
    if ($cmd) { return $cmd }

    # 3. Look directly in the usual install locations.
    $candidates = @(
        "$env:LOCALAPPDATA\Microsoft\WinGet\Links\ffmpeg.exe",
        "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\Gyan.FFmpeg*\*\bin\ffmpeg.exe",
        "$env:ProgramFiles\ffmpeg\bin\ffmpeg.exe",
        "$env:ProgramData\chocolatey\bin\ffmpeg.exe",
        "C:\ffmpeg\bin\ffmpeg.exe"
    )
    foreach ($pattern in $candidates) {
        $hit = Get-Item $pattern -ErrorAction SilentlyContinue |
               Select-Object -First 1
        if ($hit) { return $hit.FullName }
    }

    return $null
}

$ffmpeg = Find-Ffmpeg
if (-not $ffmpeg) {
    Bad "Could not find ffmpeg anywhere."
    Write-Host ""
    Write-Host "  Install it with:"
    Write-Host "      winget install --id Gyan.FFmpeg -e"
    Write-Host ""
    Write-Host "  If it is already installed somewhere unusual, point at it:"
    Write-Host "      .\live_camera.ps1 -FfmpegPath 'C:\path\to\ffmpeg.exe'"
    exit 1
}
Info "ffmpeg: $ffmpeg"

# ---------------------------------------------------------------------------
# Find the camera
#
# DirectShow identifies devices by their display name, which differs between
# machines, so we ask ffmpeg to enumerate them rather than hardcoding one.
# ---------------------------------------------------------------------------
if (-not $Device) {
    Info "Looking for video capture devices"

    # ffmpeg prints the device list to stderr and exits non-zero — both normal
    # for this command. Redirect stderr to a file via cmd.exe so PowerShell
    # never sees it as an error stream at all. Using `2>&1` here is precisely
    # what breaks on Windows PowerShell 5.1.
    $tmp = [System.IO.Path]::GetTempFileName()
    try {
        & cmd.exe /c "`"$ffmpeg`" -hide_banner -list_devices true -f dshow -i dummy 2> `"$tmp`"" | Out-Null
        $listing = Get-Content $tmp -Raw -ErrorAction SilentlyContinue
    } finally {
        Remove-Item $tmp -Force -ErrorAction SilentlyContinue
    }

    if (-not $listing) { $listing = "" }

    # Two output formats to cope with, because ffmpeg changed this in 8.x:
    #
    #   ffmpeg <= 7:   [dshow @ ...] DirectShow video devices
    #                  [dshow @ ...]  "USB2.0 HD UVC WebCam"
    #                  [dshow @ ...] DirectShow audio devices
    #
    #   ffmpeg 8.x:    [in#0 @ ...] "USB2.0 HD UVC WebCam" (video)
    #                  [in#0 @ ...] "Microphone (Realtek)" (audio)
    #
    # The newer form tags each line, the older one uses section headers. We
    # handle both so this script is not tied to one ffmpeg release.
    $found   = @()
    $inVideo = $false
    $sawHeader = $false

    foreach ($line in ($listing -split "`r?`n")) {
        if ($line -match 'Alternative name') { continue }

        # --- ffmpeg 8.x: explicit per-line tag ---
        if ($line -match '"([^"]+)"\s*\(video\)') {
            $found += $Matches[1]
            continue
        }
        if ($line -match '"([^"]+)"\s*\(audio\)') {
            continue
        }

        # --- ffmpeg <= 7: section headers ---
        if ($line -match 'DirectShow video devices') { $inVideo = $true;  $sawHeader = $true; continue }
        if ($line -match 'DirectShow audio devices') { $inVideo = $false; $sawHeader = $true; continue }
        if ($sawHeader -and $inVideo -and $line -match '"([^"]+)"') {
            $found += $Matches[1]
        }
    }

    # The @(...) is load-bearing. PowerShell collapses a single-element pipeline
    # result to a bare scalar, so with exactly one camera $found becomes the
    # STRING "USB2.0 HD UVC WebCam" and $found[0] then indexes it as a character
    # array, yielding "U". Wrapping in @() forces it to stay an array.
    $found = @($found | Select-Object -Unique)

    if ($found.Count -eq 0) {
        Bad "No DirectShow video devices found."
        Write-Host "  Check Windows Settings > Privacy > Camera and make sure"
        Write-Host "  'Let desktop apps access your camera' is On."
        exit 1
    }

    Write-Host ""
    for ($i = 0; $i -lt $found.Count; $i++) {
        Write-Host ("    [{0}] {1}" -f $i, $found[$i])
    }
    Write-Host ""

    $Device = $found[0]
    Info "Using: $Device"
    Write-Host "     (override with -Device ""exact name"" if that is wrong)"
}

# ---------------------------------------------------------------------------
# Find the WSL address
#
# WSL2 sits behind a NAT with its own IP, and that IP changes when WSL restarts,
# so it is looked up fresh every run rather than written into a config file.
# ---------------------------------------------------------------------------
Info "Locating the WSL instance"
$wslIp = (wsl -d Ubuntu-24.04 -- hostname -I 2>$null)
if ($LASTEXITCODE -ne 0 -or -not $wslIp) {
    Bad "Could not reach WSL. Is Ubuntu-24.04 running? Try: wsl -d Ubuntu-24.04"
    exit 1
}
$wslIp = ($wslIp -split '\s+')[0].Trim()
Info "WSL address: $wslIp"

$target = "udp://${wslIp}:${Port}?pkt_size=1316"

Write-Host ""
Write-Host "  ---------------------------------------------------------------"
Write-Host "   Streaming webcam -> $target"
Write-Host ""
Write-Host "   In your WSL terminal, run:"
Write-Host ""
Write-Host "       cd ~/argus" -ForegroundColor Green
Write-Host "       ./build/bin/argus -c config/live.json --viewer" -ForegroundColor Green
Write-Host ""
Write-Host "   Press Ctrl-C here to stop streaming."
Write-Host "  ---------------------------------------------------------------"
Write-Host ""

# ---------------------------------------------------------------------------
# Stream
#
# Encoder settings chosen to imitate a real IP camera's analytics substream:
#
#   -g $Fps           one keyframe per second. The pre-roll buffer can only
#                     start a clip at a keyframe, so a long keyframe interval
#                     would make clip export impossible.
#   -tune zerolatency turns off frame reordering and lookahead. We want the
#                     freshest frame, not the most efficiently compressed one.
#   -preset ultrafast keeps encoding off the critical path; this laptop needs
#                     its cores for Argus, not for compressing its own webcam.
#   mpegts over UDP   a self-describing stream a receiver can join at any time,
#                     which is what makes restarting Argus painless.
# ---------------------------------------------------------------------------
& $ffmpeg -hide_banner -loglevel warning `
    -f dshow `
    -rtbufsize 100M `
    -vcodec $InputCodec `
    -video_size "${Width}x${Height}" `
    -framerate $Fps `
    -i "video=$Device" `
    -c:v libx264 `
    -preset ultrafast `
    -tune zerolatency `
    -pix_fmt yuv420p `
    -b:v "${Bitrate}k" `
    -g $Fps `
    -f mpegts `
    $target

Write-Host ""
Info "Stream stopped."
