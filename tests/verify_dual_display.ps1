# Open one target at the same relative position on each physical monitor.
# Use the Viewer menu to visit the primary, secondary and primary in order.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
[Windows.Forms.Application]::SetHighDpiMode([Windows.Forms.HighDpiMode]::PerMonitorV2) | Out-Null
[Windows.Forms.Application]::EnableVisualStyles()
$primary = [Windows.Forms.Screen]::PrimaryScreen
$secondary = [Windows.Forms.Screen]::AllScreens | Where-Object { -not $_.Primary } | Select-Object -First 1
if (-not $secondary) { throw '需要两块处于扩展模式的显示器' }
$state = @{ Step = 0 }
$forms = @()
foreach ($screen in @($primary, $secondary)) {
    $name = if ($screen.Primary) { '主屏' } else { '副屏' }
    $form = [Windows.Forms.Form]::new()
    $form.Text = "双屏验收 · $name"
    $form.StartPosition = 'Manual'
    $form.ClientSize = [Drawing.Size]::new(340, 140)
    $form.FormBorderStyle = 'FixedDialog'
    $form.TopMost = $true
    $form.MaximizeBox = $false
    $bounds = $screen.Bounds
    $form.Location = [Drawing.Point]::new($bounds.X + [int](($bounds.Width - $form.Width)/2),
                                         $bounds.Y + [int](($bounds.Height - $form.Height)/2))
    $button = [Windows.Forms.Button]::new()
    $button.Dock = 'Fill'
    $button.BackColor = if ($screen.Primary) { 'LightBlue' } else { 'LightGreen' }
    $button.Font = [Drawing.Font]::new('Microsoft YaHei UI', 16)
    $button.Text = "点击$name"
    $button.Tag = $name
    $button.Add_MouseClick({
        param($sender, $eventArgs)
        if ($eventArgs.Button -ne [Windows.Forms.MouseButtons]::Left -or $state.Step -ge 3) { return }
        $expected = @('主屏','副屏','主屏')[$state.Step]
        if ($sender.Tag -ne $expected) {
            [Console]::WriteLine("WRONG_SCREEN expected=$expected actual=" + $sender.Tag)
            return
        }
        $state.Step++
        [Console]::WriteLine("CLICK $($state.Step) " + $sender.Tag)
        $sender.Text = "$($sender.Tag)已收到点击"
        if ($state.Step -eq 3) {
            $sender.Text = '双屏切换和点击通过'
            [Console]::WriteLine('PASS primary-secondary-primary')
        }
    })
    $form.Controls.Add($button)
    $forms += $form
}
try {
    $forms[0].Add_FormClosed({ [Windows.Forms.Application]::ExitThread() })
    $forms[1].Add_FormClosed({ [Windows.Forms.Application]::ExitThread() })
    $forms[1].Show()
    $forms[0].Show()
    [Console]::WriteLine('DUAL_DISPLAY_READY')
    [Windows.Forms.Application]::Run()
} finally {
    foreach ($form in $forms) { $form.Dispose() }
}
if ($state.Step -ne 3) { exit 1 }
