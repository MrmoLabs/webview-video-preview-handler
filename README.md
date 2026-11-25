# Explorer Video Preview

在 Windows 文件资源管理器的右侧预览窗格播放视频。打开预览窗格（`Alt+P`），然后选中视频。

- 支持注册 `.mp4`、`.m4v`、`.mkv`、`.mov`、`.webm`、`.3gp` 和 `.3g2`。能否播放取决于视频编码和本机 WebView2 Runtime。
- 支持自动播放、进度条和同目录的外置 SRT 字幕。字幕优先按视频文件名匹配，也支持剧名和集数一致的字幕。
- 单击视频画面切换播放和暂停。预览获得焦点时，方向键左右跳转 5 秒，空格切换播放和暂停，回车切换全屏，Esc 退出全屏。

## 构建和注册

需要 x64 Windows、Microsoft Edge WebView2 Runtime、Visual Studio C++ x64 Build Tools 和 NuGet CLI。从仓库根目录执行以下命令。

```powershell
nuget install Microsoft.Web.WebView2 -Version 1.0.3856.49 -OutputDirectory packages
cmd /c build_release.bat
.\Register-VideoPreview.ps1
```

注册只作用于当前 Windows 用户的预览窗格。运行 `.\Register-VideoPreview.ps1 -Uninstall` 可撤销本仓库的注册。初始音量和自动播放选项在 `bin\WebViewVideoPreview.ini` 中设置。

## 来源与许可

本项目基于 [Stagnating/webview-video-preview-handler v1.0.2](https://github.com/Stagnating/webview-video-preview-handler/tree/v1.0.2)，沿用 [MIT 许可证](LICENSE)。
