# AirSpool

把 Windows 上的打印机共享给同一局域网内的 iPhone、iPad 和 Mac，直接用系统自带的「打印」功能即可。

支持 Windows 7 SP1 及以上版本。内置 AirPrint 设备发现，无需另装 Bonjour。

## 下载与使用

在 [Releases](https://github.com/Ziyang-Bai/AirSpool/releases) 下载对应版本

1. 在 Windows 上安装打印机驱动，确认能正常打印。
2. 完整解压下载包，运行 `AirSpool.exe`。
3. 点击 **Start service**，按提示授权安装服务。
4. 选中打印机，勾选 **Share via AirPrint**。
5. 在苹果设备上打开「打印」，选择 `AirSpool - 打印机名称`。

## 打印与排查

- 支持 PDF、JPEG、PNG 和 Apple Raster（URF）。纸张、彩色、双面等选项取决于打印机和驱动。
- 搜不到打印机时，请确认两台设备在同一局域网，且网络允许 mDNS 组播（UDP 5353）。点击 **Logging** 查看日志。
- IPP 默认使用 TCP 631 端口。
- 配置和日志保存在 `%ProgramData%\AirSpool`。使用 Microsoft Print to PDF 时，文件自动保存到该目录下的 `output` 文件夹。

## 感谢

基于 wxWidgets 3.2.8.1 和 PDFium 5323 技术构建。

## 许可

[Apache License 2.0](LICENSE)。第三方组件沿用各自的许可证。
