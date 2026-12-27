[English](README.md) | [简体中文](README.zh-CN.md)

# CarPlay 界面字体

生成的 CarPlay UI 字体源自字重 400 的 [Noto Sans SC](https://github.com/google/fonts/tree/main/ofl/notosanssc)，使用 [SIL Open Font License 1.1](OFL.txt)。版权为 Adobe 2014–2021。上游保留字体名称 Source，派生字体使用不同名称。分发时保留许可证。

正文样式以 Inter 为主，LVGL 按字符回退到相近尺寸的 Noto Sans SC 子集（16、18、24 或 30 像素）。四套子集共用从界面文案和翻译提取的字符集，再回退到 18 像素压缩字库和提供 LVGL 符号的 Montserrat。「正在播放」和「路线引导」的手机内容直接使用共享的 18 像素完整字库。切换界面语言时更新文案，控件保留字体样式和行高。车速及 SOC 大数字继续使用独立的数字子集。

新增界面文案后运行 `python tools/generate_ui_fonts.py --check`。CI 运行同一项覆盖检查，无需字体转换工具。更新子集时，在仓库之外安装 fontTools 4.67.0 和 lv_font_conv 1.5.3，再在 Demo 根目录运行 `python tools/generate_ui_fonts.py <NotoSansSC-variable.ttf> <lv_font_conv.js>`。加 `--full` 可重新生成共享的动态字库。字形覆盖以源字体为准，增加界面语言时需在预览中检查文字系统、字形整形和排版。固件直接使用仓库内生成的 C 文件。

Linux 两个启动器在 Montserrat 之前增加 CarPlay Media，补充 17,579 个码位，覆盖扩展汉字、全部现代韩文音节、泰文、希伯来文和阿拉伯文等。LVGL 负责双向文本和阿拉伯文整形。表情符号仅部分覆盖。

更新共享字库后，在安装上述工具的 Debian 主机上安装 fonts-noto-cjk 和 fonts-noto-core，在 Demo 根目录执行 `python3 tools/generate_media_font.py <lv_font_conv.js>`。生成器从 Noto Sans CJK Regular 提取 SC 字体，跳过共享字库中已有的码位。Linux 构建直接嵌入位图并安装字体许可证。
