param(
    [string]$Fixture,
    [switch]$Verify,
    [switch]$VerifyCleared
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type -ReferencedAssemblies System.Windows.Forms, System.Drawing -TypeDefinition @'
using System;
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
    public static extern IntPtr GetAncestor(IntPtr window, uint flags);
    [DllImport("dwmapi.dll")]
    public static extern int DwmGetWindowAttribute(IntPtr window, uint attribute, out Rect rect, int size);
    [DllImport("user32.dll")]
    public static extern bool SetProcessDpiAwarenessContext(IntPtr context);
    [DllImport("user32.dll")]
    public static extern bool SetWindowPos(IntPtr window, IntPtr insertAfter, int x, int y, int width, int height, uint flags);
}
'@
[void][PassiveFixture]::SetProcessDpiAwarenessContext([IntPtr](-4))

if ($VerifyCleared) {
    $overlay = [PassiveFixture]::FindWindow('AgentFactoryScreenAnnotator', 'Screen Annotator')
    if ($overlay -eq [IntPtr]::Zero -or [PassiveFixture]::IsWindowVisible($overlay)) {
        throw 'MCP clear did not hide the overlay while keeping the server available.'
    }
    Write-Output 'MCP clear hid the overlay'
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
    $overlay = [PassiveFixture]::FindWindow('AgentFactoryScreenAnnotator', 'Screen Annotator')
    if ($overlay -eq [IntPtr]::Zero -or ![PassiveFixture]::IsWindowVisible($overlay)) {
        throw 'The overlay is not visible after annotation.'
    }
    if ([PassiveFixture]::GetForegroundWindow().ToInt64() -ne [long]$env:SCREEN_ANNOTATOR_FOREGROUND) {
        throw 'The overlay changed the foreground window.'
    }
    $rect = New-Object PassiveFixture+Rect
    if (![PassiveFixture]::GetWindowRect($overlay, [ref]$rect)) {
        throw 'Unable to read the overlay bounds.'
    }
    $target = [PassiveFixture]::FindWindow([NullString]::Value, $env:SCREEN_ANNOTATOR_FIXTURE)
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
    $deadline = [DateTime]::UtcNow.AddSeconds(2)
    do {
        Start-Sleep -Milliseconds 25
        [void][PassiveFixture]::GetWindowRect($overlay, [ref]$moved)
        $matches = [PassiveFixture]::IsWindowVisible($overlay) -and
            $moved.Left -eq ($rect.Left + 42) -and $moved.Top -eq ($rect.Top + 27)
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
    $timer = New-Object System.Windows.Forms.Timer
    $timer.Interval = 100
    $timer.Add_Tick({
        $timer.Stop()
        # The child console uses SW_HIDE. Show the test form without activating it.
        [void][PassiveFixture]::SetWindowPos($form.Handle, [IntPtr]::Zero, 0, 0, 0, 0, 0x53)
    })
    $timer.Start()
    [System.Windows.Forms.Application]::Run($form)
    $timer.Dispose()
    exit 0
}

$fixtureTitle = "Screen Annotator Test $PID"
$child = Start-Process -FilePath powershell.exe -WindowStyle Hidden -PassThru -ArgumentList @(
    '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"{0}"' -f $PSCommandPath),
    '-Fixture', ('"{0}"' -f $fixtureTitle)
)
try {
    $deadline = [DateTime]::UtcNow.AddSeconds(10)
    while (![PassiveFixture]::IsWindowVisible([PassiveFixture]::FindWindow([NullString]::Value, $fixtureTitle)) -and
           [DateTime]::UtcNow -lt $deadline) {
        if ($child.HasExited) { throw "The fixture exited with code $($child.ExitCode)." }
        Start-Sleep -Milliseconds 100
    }
    if (![PassiveFixture]::IsWindowVisible([PassiveFixture]::FindWindow([NullString]::Value, $fixtureTitle))) {
        $child.Refresh()
        throw "The fixture window did not open. Detected title: $($child.MainWindowTitle)"
    }
    $env:SCREEN_ANNOTATOR_FOREGROUND = [PassiveFixture]::GetForegroundWindow().ToInt64().ToString()
    $env:SCREEN_ANNOTATOR_FIXTURE = $fixtureTitle
    $env:SCREEN_ANNOTATOR_VERIFY_SCRIPT = $PSCommandPath
    & node (Join-Path $PSScriptRoot 'smoke.cjs') $fixtureTitle
    if ($LASTEXITCODE -ne 0) { throw "Desktop verification exited with code $LASTEXITCODE." }
} finally {
    if (!$child.HasExited) { Stop-Process -Id $child.Id }
}
