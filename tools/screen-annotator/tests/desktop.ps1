param(
    [string]$Fixture,
    [switch]$Verify,
    [switch]$VerifyCleared,
    [switch]$Dismiss,
    [int]$ExpectedMarks = -1,
    [switch]$ResizeFixture,
    [string]$VerifyPaint
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type -ReferencedAssemblies System.Windows.Forms, System.Drawing -TypeDefinition @'
using System;
using System.Drawing;
using System.Runtime.InteropServices;
using System.Windows.Forms;
public class PassiveFixture : Form {
    protected override bool ShowWithoutActivation { get { return true; } }
    [StructLayout(LayoutKind.Sequential)]
    public struct Rect { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)]
    public struct Point { public int X, Y; }
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr FindWindow(string cls, string title);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string cls, string title);
    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
    [DllImport("user32.dll")]
    public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr window, out Rect rect);
    [DllImport("user32.dll")]
    public static extern IntPtr GetWindow(IntPtr window, uint command);
    [DllImport("user32.dll")]
    public static extern IntPtr WindowFromPoint(Point point);
    [DllImport("user32.dll")]
    public static extern IntPtr GetDC(IntPtr window);
    [DllImport("user32.dll")]
    public static extern int ReleaseDC(IntPtr window, IntPtr dc);
    [DllImport("gdi32.dll")]
    static extern bool BitBlt(IntPtr dest, int x, int y, int width, int height, IntPtr source,
        int sourceX, int sourceY, uint flags);
    public static int ReadDesktopPixel(IntPtr dc, int x, int y) {
        using (var bitmap = new Bitmap(1, 1)) {
            using (var graphics = Graphics.FromImage(bitmap)) {
                var dest = graphics.GetHdc();
                try {
                    if (!BitBlt(dest, 0, 0, 1, 1, dc, x, y, 0x40CC0020)) {
                        throw new InvalidOperationException("Could not capture the desktop pixel.");
                    }
                } finally {
                    graphics.ReleaseHdc(dest);
                }
            }
            return bitmap.GetPixel(0, 0).ToArgb() & 0xffffff;
        }
    }
    [DllImport("user32.dll")]
    public static extern IntPtr GetAncestor(IntPtr window, uint flags);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr SendMessageTimeout(IntPtr window, uint message, IntPtr wParam,
        IntPtr lParam, uint flags, uint timeout, out IntPtr result);
    [DllImport("dwmapi.dll")]
    public static extern int DwmGetWindowAttribute(IntPtr window, uint attribute, out Rect rect, int size);
    [DllImport("user32.dll")]
    public static extern bool SetProcessDpiAwarenessContext(IntPtr context);
    [DllImport("user32.dll")]
    public static extern bool SetWindowPos(IntPtr window, IntPtr insertAfter, int x, int y, int width, int height, uint flags);
}
'@
[void][PassiveFixture]::SetProcessDpiAwarenessContext([IntPtr](-4))

if ($VerifyPaint) {
    $target = [PassiveFixture]::FindWindow([NullString]::Value, $env:SCREEN_ANNOTATOR_FIXTURE)
    $bounds = New-Object PassiveFixture+Rect
    if ([PassiveFixture]::DwmGetWindowAttribute($target, 9, [ref]$bounds, 16) -ne 0) {
        throw 'Unable to read the fixture frame bounds.'
    }
    $dc = [PassiveFixture]::GetDC([IntPtr]::Zero)
    if ($dc -eq [IntPtr]::Zero) { throw 'Unable to read the desktop pixels.' }
    try {
        foreach ($sample in ($VerifyPaint -split ';')) {
            $x, $y = $sample -split ','
            $deadline = [DateTime]::UtcNow.AddSeconds(2)
            do {
                $pixel = [PassiveFixture]::ReadDesktopPixel($dc, ($bounds.Left + [int]$x), ($bounds.Top + [int]$y))
                if ($pixel -eq 0x00FFD35C) { break }
                Start-Sleep -Milliseconds 25
            } while ([DateTime]::UtcNow -lt $deadline)
            if ($pixel -ne 0x00FFD35C) { throw "Missing highlight at $sample. Actual pixel: $pixel." }
        }
        Write-Output "Found highlights at $VerifyPaint"
    } finally {
        [void][PassiveFixture]::ReleaseDC([IntPtr]::Zero, $dc)
    }
    exit 0
}

function Get-VisibleWindows([string]$Class) {
    $window = [IntPtr]::Zero
    while ($true) {
        $window = [PassiveFixture]::FindWindowEx([IntPtr]::Zero, $window, $Class, [NullString]::Value)
        if ($window -eq [IntPtr]::Zero) { return }
        $ownerId = [uint32]0
        [void][PassiveFixture]::GetWindowThreadProcessId($window, [ref]$ownerId)
        if ($ownerId -eq [uint32]$env:SCREEN_ANNOTATOR_SERVER -and [PassiveFixture]::IsWindowVisible($window)) {
            $window
        }
    }
}

if ($ResizeFixture) {
    $target = [PassiveFixture]::FindWindow([NullString]::Value, $env:SCREEN_ANNOTATOR_FIXTURE)
    $rect = New-Object PassiveFixture+Rect
    if (![PassiveFixture]::GetWindowRect($target, [ref]$rect) -or
        ![PassiveFixture]::SetWindowPos($target, [IntPtr]::Zero, 0, 0,
            ($rect.Right - $rect.Left + 30), ($rect.Bottom - $rect.Top), 0x16)) {
        throw 'Could not resize the first fixture.'
    }
}

if ($ExpectedMarks -ge 0) {
    $deadline = [DateTime]::UtcNow.AddSeconds(2)
    do {
        $count = @(Get-VisibleWindows 'AgentFactoryScreenAnnotator').Count
        if ($count -eq $ExpectedMarks) {
            Write-Output "Found $count visible annotations"
            exit 0
        }
        Start-Sleep -Milliseconds 25
    } while ([DateTime]::UtcNow -lt $deadline)
    throw "Expected $ExpectedMarks visible annotations, found $count."
}

if ($VerifyCleared -or $Dismiss) {
    if ($Dismiss) {
        $rect = New-Object PassiveFixture+Rect
        $point = New-Object PassiveFixture+Point
        $close = $null
        foreach ($candidate in (Get-VisibleWindows 'AgentFactoryScreenAnnotatorClose')) {
            if (![PassiveFixture]::GetWindowRect($candidate, [ref]$rect)) { continue }
            $point.X = [int](($rect.Left + $rect.Right) / 2)
            $point.Y = [int](($rect.Top + $rect.Bottom) / 2)
            $hit = [PassiveFixture]::WindowFromPoint($point)
            if ($hit -eq $candidate) {
                $close = $candidate
                break
            }
            Write-Output "Close button $candidate at ($($point.X), $($point.Y)) is covered by window $hit."
        }
        if ($null -eq $close) {
            throw 'No close button received the pointer.'
        }
        $clientPoint = [IntPtr]((($point.Y - $rect.Top) -shl 16) -bor ($point.X - $rect.Left))
        $result = [IntPtr]::Zero
        foreach ($message in 0x0201, 0x0202) {
            if ([PassiveFixture]::SendMessageTimeout($close, $message, [IntPtr]::Zero, $clientPoint,
                    0x0002, 2000, [ref]$result) -eq [IntPtr]::Zero) {
                throw 'Unable to send a click to the close button.'
            }
        }
    }
    if (@(Get-VisibleWindows 'AgentFactoryScreenAnnotator').Count -or
        @(Get-VisibleWindows 'AgentFactoryScreenAnnotatorClose').Count) {
        throw 'Dismissing the annotations left a mark or close button visible.'
    }
    if ([PassiveFixture]::GetForegroundWindow().ToInt64() -ne [long]$env:SCREEN_ANNOTATOR_FOREGROUND) {
        throw 'Dismissing the annotation changed the foreground window.'
    }
    Write-Output 'Dismissal hid all marks and close buttons without changing focus'
    exit 0
}

function Wait-OverlayAbove($Overlay, $Target, $Phase) {
    $deadline = [DateTime]::UtcNow.AddSeconds(2)
    do {
        $above = [PassiveFixture]::GetWindow($Target, 3)
        while ($above -ne [IntPtr]::Zero -and $above -ne $Overlay) {
            $above = [PassiveFixture]::GetWindow($above, 3)
        }
        if ($above -eq $Overlay) { return }
        Start-Sleep -Milliseconds 25
    } while ([DateTime]::UtcNow -lt $deadline)
    throw "Windows placed the overlay behind the target during $Phase."
}

if ($Verify) {
    $overlay = @(Get-VisibleWindows 'AgentFactoryScreenAnnotator')[0]
    if ($null -eq $overlay) {
        throw 'The overlay is not visible after annotation.'
    }
    $rect = New-Object PassiveFixture+Rect
    if (![PassiveFixture]::GetWindowRect($overlay, [ref]$rect)) {
        throw 'Unable to read the overlay bounds.'
    }
    $close = @(Get-VisibleWindows 'AgentFactoryScreenAnnotatorClose')[0]
    $closeRect = New-Object PassiveFixture+Rect
    if ($null -eq $close -or ![PassiveFixture]::GetWindowRect($close, [ref]$closeRect)) {
        throw 'The close button is not visible after annotation.'
    }
    $target = [PassiveFixture]::FindWindow([NullString]::Value, $env:SCREEN_ANNOTATOR_FIXTURE)
    $foreground = [PassiveFixture]::GetForegroundWindow().ToInt64()
    if ($foreground -ne [long]$env:SCREEN_ANNOTATOR_FOREGROUND) {
        throw "Foreground changed from $env:SCREEN_ANNOTATOR_FOREGROUND to $foreground. Fixture: $target. Overlay: $overlay. Close button: $close."
    }
    Wait-OverlayAbove $overlay $target 'initial display'
    $bounds = New-Object PassiveFixture+Rect
    if ([PassiveFixture]::DwmGetWindowAttribute($target, 9, [ref]$bounds, 16) -ne 0) {
        throw 'Unable to read the fixture frame bounds.'
    }
    $mark = New-Object PassiveFixture+Point
    $mark.X = $bounds.Left + 96
    $mark.Y = $bounds.Top + 50
    if ($mark.X -lt $rect.Left -or $mark.X -ge $rect.Right -or $mark.Y -lt $rect.Top -or $mark.Y -ge $rect.Bottom) {
        throw 'The overlay did not cover the requested mark.'
    }
    $hit = [PassiveFixture]::GetAncestor([PassiveFixture]::WindowFromPoint($mark), 2)
    if ($hit -ne $target) {
        throw 'The pointer did not reach the target window at the mark.'
    }
    $original = New-Object PassiveFixture+Rect
    [void][PassiveFixture]::GetWindowRect($target, [ref]$original)
    if (![PassiveFixture]::SetWindowPos($target, [IntPtr]::Zero, ($original.Left + 42), ($original.Top + 27), 0, 0, 0x15)) {
        throw 'Could not move the fixture window.'
    }
    $moved = New-Object PassiveFixture+Rect
    $closeMoved = New-Object PassiveFixture+Rect
    $deadline = [DateTime]::UtcNow.AddSeconds(2)
    do {
        Start-Sleep -Milliseconds 25
        [void][PassiveFixture]::GetWindowRect($overlay, [ref]$moved)
        [void][PassiveFixture]::GetWindowRect($close, [ref]$closeMoved)
        $matches = [PassiveFixture]::IsWindowVisible($overlay) -and
            [PassiveFixture]::IsWindowVisible($close) -and
            $moved.Left -eq ($rect.Left + 42) -and $moved.Top -eq ($rect.Top + 27) -and
            $closeMoved.Left -eq ($closeRect.Left + 42) -and $closeMoved.Top -eq ($closeRect.Top + 27)
    } until ($matches -or [DateTime]::UtcNow -ge $deadline)
    if (!$matches) { throw 'The annotation did not stay attached when the target window moved.' }
    if (![PassiveFixture]::SetWindowPos($target, [IntPtr](-1), 0, 0, 0, 0, 0x13)) {
        throw 'Could not raise the fixture window.'
    }
    Wait-OverlayAbove $overlay $target 'foreground restacking'
    if ([PassiveFixture]::GetForegroundWindow().ToInt64() -ne [long]$env:SCREEN_ANNOTATOR_FOREGROUND) {
        throw 'Moving the overlay changed the foreground window.'
    }
    $mark.X += 42
    $mark.Y += 27
    $hit = [PassiveFixture]::GetAncestor([PassiveFixture]::WindowFromPoint($mark), 2)
    if ($hit -ne $target) { throw 'The moved annotation intercepted the pointer.' }
    Write-Output 'Overlay stays above the target on move and raise without intercepting the pointer or changing focus'
    exit 0
}

if ($Fixture) {
    $form = New-Object PassiveFixture
    $form.Text = $Fixture
    $form.Width = 470
    $form.Height = 250
    $form.StartPosition = 'CenterScreen'
    $form.BackColor = [System.Drawing.Color]::White
    $button = New-Object System.Windows.Forms.Button
    $button.Text = 'Save'
    $button.Location = New-Object System.Drawing.Point 36, 22
    $button.Size = New-Object System.Drawing.Size 120, 35
    $button.TabStop = $false
    $form.Controls.Add($button)
    $second = New-Object PassiveFixture
    $second.Text = "$Fixture Secondary"
    $second.Size = $form.Size
    $second.StartPosition = 'Manual'
    $second.BackColor = [System.Drawing.Color]::White
    $timer = New-Object System.Windows.Forms.Timer
    $timer.Interval = 100
    $timer.Add_Tick({
        $timer.Stop()
        # Keep other apps from covering the hit-test points without taking focus.
        [void][PassiveFixture]::SetWindowPos($form.Handle, [IntPtr](-1), 0, 0, 0, 0, 0x53)
        [void][PassiveFixture]::SetWindowPos($second.Handle, [IntPtr](-1),
            ($form.Left + 265), ($form.Top + 50), 0, 0, 0x51)
    })
    $timer.Start()
    [System.Windows.Forms.Application]::Run($form)
    $timer.Dispose()
    exit 0
}

$fixtureTitle = "Screen Annotator Test $PID"
$secondTitle = "$fixtureTitle Secondary"
$child = Start-Process -FilePath powershell.exe -WindowStyle Hidden -PassThru -ArgumentList @(
    '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"{0}"' -f $PSCommandPath),
    '-Fixture', ('"{0}"' -f $fixtureTitle)
)
try {
    $deadline = [DateTime]::UtcNow.AddSeconds(10)
    while ((![PassiveFixture]::IsWindowVisible([PassiveFixture]::FindWindow([NullString]::Value, $fixtureTitle)) -or
            ![PassiveFixture]::IsWindowVisible([PassiveFixture]::FindWindow([NullString]::Value, $secondTitle))) -and
           [DateTime]::UtcNow -lt $deadline) {
        if ($child.HasExited) { throw "The fixture exited with code $($child.ExitCode)." }
        Start-Sleep -Milliseconds 100
    }
    if (![PassiveFixture]::IsWindowVisible([PassiveFixture]::FindWindow([NullString]::Value, $fixtureTitle)) -or
        ![PassiveFixture]::IsWindowVisible([PassiveFixture]::FindWindow([NullString]::Value, $secondTitle))) {
        $child.Refresh()
        throw "The fixture windows did not open. Detected title: $($child.MainWindowTitle)"
    }
    $env:SCREEN_ANNOTATOR_FOREGROUND = [PassiveFixture]::GetForegroundWindow().ToInt64().ToString()
    $env:SCREEN_ANNOTATOR_FIXTURE = $fixtureTitle
    $env:SCREEN_ANNOTATOR_VERIFY_SCRIPT = $PSCommandPath
    & node (Join-Path $PSScriptRoot 'smoke.cjs') $fixtureTitle $secondTitle
    if ($LASTEXITCODE -ne 0) { throw "Desktop verification exited with code $LASTEXITCODE." }
} finally {
    if (!$child.HasExited) { Stop-Process -Id $child.Id }
}
