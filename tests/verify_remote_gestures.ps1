# Run on the primary screen of the Host in an STA PowerShell 7 process.
# This window observes only its own controls. Run all gestures from the Viewer.
param([switch]$ReportTestPoints)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
if ($ReportTestPoints) {
    [void][Windows.Forms.Application]::SetHighDpiMode([Windows.Forms.HighDpiMode]::SystemAware)
}
[Windows.Forms.Application]::EnableVisualStyles()
$form = [Windows.Forms.Form]::new()
$form.Text = '远程操作验证'
$form.Font = [Drawing.Font]::new('Microsoft YaHei UI', 12)
$form.ClientSize = [Drawing.Size]::new(590, 330)
$form.FormBorderStyle = 'FixedDialog'
$form.MaximizeBox = $false
$form.TopMost = $true
$form.StartPosition = 'Manual'
$area = [Windows.Forms.Screen]::PrimaryScreen.WorkingArea
$form.Location = [Drawing.Point]::new($area.X + [int](($area.Width - $form.Width) / 2), $area.Y + [int](($area.Height - $form.Height) / 2))

function Add-Label($text, $x, $y, $width, $height) {
    $label = [Windows.Forms.Label]::new()
    $label.Text = $text
    $label.TextAlign = 'MiddleLeft'
    $label.SetBounds($x, $y, $width, $height)
    $form.Controls.Add($label)
    return $label
}

$right = Add-Label '1. 在这里点右键，选择“确认右键”' 20 16 550 54
$right.BorderStyle = 'FixedSingle'
$menu = [Windows.Forms.ContextMenuStrip]::new()
$item = $menu.Items.Add('确认右键')
$right.ContextMenuStrip = $menu

$null = Add-Label '2. 按住蓝块，从左拖到右边的方框再松开' 20 82 550 30
$source = Add-Label '拖动我' 22 119 143 60
$source.TextAlign = 'MiddleCenter'
$source.BackColor = [Drawing.Color]::SteelBlue
$source.ForeColor = [Drawing.Color]::White
$target = Add-Label '放到这里' 333 119 235 60
$target.TextAlign = 'MiddleCenter'
$target.BorderStyle = 'FixedSingle'
$target.AllowDrop = $true

$null = Add-Label '3. 左键点一下文本框，然后按 Ctrl+A 全选并松开' 20 193 550 36
$edit = [Windows.Forms.TextBox]::new()
$edit.SetBounds(22, 235, 546, 35)
$edit.Text = 'Select this entire line'
$edit.ReadOnly = $true
$edit.HideSelection = $false
$form.Controls.Add($edit)
$status = Add-Label '' 20 280 550 39
$state = @{ RightDown = $false; MenuFromMouse = $false; Right = $false; Drag = $false; Shortcut = $false
            StartPoint = $null; Chord = $false; Selected = $false; LiveDrag = $false }
$format = 'Chromium.RemoteDesktop.InputChallenge'
$token = [Guid]::NewGuid().ToString('N')

function Update-Status {
    $done = @('Right','Drag','Shortcut' | Where-Object { $state[$_] }).Count
    $status.Text = if ($done -eq 3) { '右键、拖放、Ctrl+A 全部通过' } else { "已通过 $done / 3" }
}
# A physical right-button press on this label must precede the context menu.
$right.Add_MouseDown({ $state.RightDown = $_.Button -eq [Windows.Forms.MouseButtons]::Right })
$menu.Add_Opened({
    $state.MenuFromMouse = $state.RightDown
    $state.RightDown = $false
    if ($ReportTestPoints) {
        $bounds = $item.Bounds
        $point = $menu.PointToScreen([Drawing.Point]::new($bounds.X + $bounds.Width / 2, $bounds.Y + $bounds.Height / 2))
        [Console]::WriteLine("POINT MENU $($point.X) $($point.Y)")
    }
})
$item.Add_Click({
    if (!$state.MenuFromMouse -or $state.Right) { return }
    $state.Right = $true
    $right.Text = '1. 右键菜单已通过'
    [Console]::WriteLine('PASS RIGHT_CONTEXT_MENU')
    Update-Status
})
$menu.Add_Closed({ $state.RightDown = $false })

$source.Add_MouseDown({
    $state.StartPoint = if ($_.Button -eq [Windows.Forms.MouseButtons]::Left) { $_.Location } else { $null }
    if ($ReportTestPoints -and $null -ne $state.StartPoint) { [Console]::WriteLine('GESTURE LEFT_DOWN') }
})
$source.Add_MouseUp({ $state.StartPoint = $null })
$source.Add_MouseMove({
    if ($state.Drag -or $null -eq $state.StartPoint -or $_.Button -ne [Windows.Forms.MouseButtons]::Left) { return }
    $distance = [Math]::Abs($_.X - $state.StartPoint.X) + [Math]::Abs($_.Y - $state.StartPoint.Y)
    if ($distance -lt [Windows.Forms.SystemInformation]::DragSize.Width) { return }
    $state.StartPoint = $null
    $data = [Windows.Forms.DataObject]::new()
    $data.SetData($format, $false, $token)
    $state.LiveDrag = $true
    if ($ReportTestPoints) { [Console]::WriteLine('GESTURE DRAG_START') }
    try { [void]$source.DoDragDrop($data, [Windows.Forms.DragDropEffects]::Move) }
    finally { $state.LiveDrag = $false }
})
$target.Add_DragEnter({
    if ($state.LiveDrag -and $_.Data.GetDataPresent($format, $false)) {
        $_.Effect = [Windows.Forms.DragDropEffects]::Move
        if ($ReportTestPoints) { [Console]::WriteLine('GESTURE DRAG_ENTER') }
    }
})
$target.Add_DragDrop({
    if ($state.Drag -or !$state.LiveDrag -or $_.Data.GetData($format, $false) -cne $token) { return }
    $drop = $target.PointToClient([Drawing.Point]::new($_.X, $_.Y))
    if (!$target.ClientRectangle.Contains($drop)) { return }
    $state.Drag = $true
    $source.Text = '已拖出'
    $target.Text = '已收到拖放'
    $target.BackColor = [Drawing.Color]::PaleGreen
    [Console]::WriteLine('PASS LEFT_DRAG_DROP')
    Update-Status
})

# WinForms may consume Ctrl+A in TextBox.ProcessCmdKey before KeyDown fires.
# PreviewKeyDown observes the chord while preserving the native Select All action.
$edit.Add_PreviewKeyDown({
    if ($state.Shortcut) { return }
    if ($_.KeyCode -eq [Windows.Forms.Keys]::A -and $_.Modifiers -eq [Windows.Forms.Keys]::Control) {
        $state.Chord = $true
    }
})
$edit.Add_KeyUp({
    if ($state.Shortcut) { return }
    # The native edit can consume A's KeyDown as a command. A's KeyUp still
    # identifies the chord if Ctrl is down and the edit owns the selection.
    if ($_.KeyCode -eq [Windows.Forms.Keys]::A -and $_.Modifiers -eq [Windows.Forms.Keys]::Control) {
        $state.Chord = $true
    }
    if (!$state.Chord) { return }
    if ($edit.SelectionLength -eq $edit.TextLength -and $edit.TextLength -gt 0) { $state.Selected = $true }
    if (!$state.Selected -or [Windows.Forms.Control]::ModifierKeys -ne [Windows.Forms.Keys]::None) { return }
    $state.Shortcut = $true
    [Console]::WriteLine('PASS CTRL_A_SELECT_ALL_AND_RELEASE')
    Update-Status
})
$edit.Add_Leave({ $state.Chord = $false; $state.Selected = $false })
Update-Status
$form.Add_Shown({
    $form.ActiveControl = $null
    $form.Activate()
    if ($ReportTestPoints) {
        foreach ($name in @('right','source','target','edit')) {
            $control = (Get-Variable $name -ValueOnly)
            $point = $control.PointToScreen([Drawing.Point]::new($control.Width / 2, $control.Height / 2))
            [Console]::WriteLine("POINT $($name.ToUpperInvariant()) $($point.X) $($point.Y)")
        }
    }
    [Console]::WriteLine('EXTENDED_WINDOW_READY')
})
try { [void]$form.ShowDialog() } finally { $menu.Dispose(); $form.Dispose() }
if (!$state.Right -or !$state.Drag -or !$state.Shortcut) { exit 1 }

