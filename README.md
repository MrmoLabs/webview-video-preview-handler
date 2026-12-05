# Explorer Video Preview

在 Windows 文件资源管理器的右侧预览窗格播放视频。打开预览窗格（`Alt+P`），然后选中视频。

- 支持注册 `.mp4`、`.m4v`、`.mkv`、`.mov`、`.webm`、`.3gp`、`.3g2` 和 `.avi`。常见编码由 WebView2 播放。遇到 WebView2 不支持的编码（例如部分使用 MPEG-4 Part 2 的旧 MP4），会尝试用 Windows Media Foundation 直接播放原文件。
- 两种播放器都支持自动播放、进度条和全屏。WebView2 播放时可显示同目录的外置 SRT 字幕，优先按视频文件名匹配，也支持剧名和集数一致的字幕。
- 单击视频画面切换播放和暂停。预览获得焦点时，短按左右方向键跳转 5 秒，长按连续快进或快退，空格切换播放和暂停，回车切换全屏，Esc 退出全屏。

## 构建和注册

需要 x64 Windows、Microsoft Edge WebView2 Runtime、Visual Studio C++ x64 Build Tools 和 NuGet CLI。从仓库根目录执行以下命令。

```powershell
nuget install Microsoft.Web.WebView2 -Version 1.0.3856.49 -OutputDirectory packages
cmd /c build_release.bat
.\Register-VideoPreview.ps1
```

注册只作用于当前 Windows 用户的预览窗格。运行 `.\Register-VideoPreview.ps1 -Uninstall` 可撤销本仓库的注册。初始音量和自动播放选项在 `bin\WebViewVideoPreview.ini` 中设置。

在部分 Windows 桌面环境，预览宿主收不到快捷键。登录后可以启动本仓库构建的键盘转发程序，单击预览画面后再使用快捷键。

```powershell
Start-Process -FilePath .\bin\PreviewKeyboardRelay.exe -WindowStyle Hidden
```

该程序使用当前用户的普通桌面权限，只在本扩展的播放器窗口获得焦点时转发播放器快捷键。关闭程序可在任务管理器中结束 `PreviewKeyboardRelay.exe`，注销后也会自动结束。

## 来源与许可

本项目基于 [Stagnating/webview-video-preview-handler v1.0.2](https://github.com/Stagnating/webview-video-preview-handler/tree/v1.0.2)，沿用 [MIT 许可证](LICENSE)。
