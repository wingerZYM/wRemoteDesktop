# During a live two-PC session, run this on the Host desktop. Only the operator
# at the remote Viewer should interact with this window. No global input hooks.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
[Windows.Forms.Application]::EnableVisualStyles()
$form = [Windows.Forms.Form]::new()
$form.Text = '远程桌面键鼠验证'
$form.Font = [Drawing.Font]::new('Microsoft YaHei UI', 12)
$form.ClientSize = [Drawing.Size]::new(510, 252)
$form.StartPosition = 'Manual'
$area = [Windows.Forms.Screen]::PrimaryScreen.WorkingArea
$form.Location = [Drawing.Point]::new($area.X + [int](($area.Width - $form.Width) / 2), $area.Y + [int](($area.Height - $form.Height) / 2))
$form.TopMost = $true
$form.MaximizeBox = $false
$form.FormBorderStyle = 'FixedDialog'
$challenge = [Security.Cryptography.RandomNumberGenerator]::GetInt32(1000,10000).ToString()
$title = [Windows.Forms.Label]::new()
$title.Text = '在控制端完成以下两步'
$title.SetBounds(22,16,465,32)
$target = [Windows.Forms.Button]::new()
$target.Text = '1. 用鼠标左键点这里'
$target.SetBounds(22,60,290,43)
$hint = [Windows.Forms.Label]::new()
$hint.Text = '2. 用键盘输入画面上的数字   ' + $challenge
$hint.SetBounds(22,118,465,34)
$edit = [Windows.Forms.TextBox]::new()
$edit.SetBounds(24,157,170,35)
$edit.Enabled = $false
$edit.ShortcutsEnabled = $false
$edit.MaxLength = 4
$status = [Windows.Forms.Label]::new()
$status.Text = '等待远端点击'
$status.SetBounds(22,205,465,32)
$form.Controls.AddRange(@($title,$target,$hint,$edit,$status))
$state = @{ Click = $false; Down = 0; Completed = $false }
$target.Add_MouseClick({
    if ($_.Button -ne [Windows.Forms.MouseButtons]::Left -or $state.Click) { return }
    $state.Click = $true
    [Console]::WriteLine('MOUSE_LEFT_CLICK')
    $target.Text = '已收到鼠标左键'
    $status.Text = '已收到点击，等待键盘输入'
    $edit.Enabled = $true
    [void]$edit.Focus()
})
$edit.Add_KeyDown({
    $key = [int]$_.KeyCode
    if (($key -ge 48 -and $key -le 57) -or ($key -ge 96 -and $key -le 105)) { $state.Down++ }
})
$edit.Add_TextChanged({
    if ($state.Completed -or !$state.Click -or $state.Down -lt 4 -or $edit.Text -cne $challenge) { return }
    $state.Completed = $true
    $status.Text = '画面、鼠标和键盘验证通过'
    $edit.ReadOnly = $true
    [Console]::WriteLine('DISPLAY_CHALLENGE_AND_KEYSTROKES_OK')
})
$form.Add_Shown({ $form.Activate(); [Console]::WriteLine('INPUT_WINDOW_READY') })
[void]$form.ShowDialog()
$form.Dispose()
if (!$state.Completed) { exit 1 }

