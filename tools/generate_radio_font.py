"""生成电台中文名字字库：GB2312 汉字、常见中文标点及 ASCII，14 px / 1 bpp。"""
from pathlib import Path
import argparse
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--converter", default="lv_font_conv")
parser.add_argument("--check", action="store_true", help="重新生成并核对已提交字库")
args = parser.parse_args()
converter = shutil.which(args.converter)
if not converter:
    parser.error("找不到转换器，请按 fonts/README.md 安装 lv_font_conv 1.5.3")
converter = str(Path(converter).resolve())
version = subprocess.check_output([converter, "--version"], text=True).strip()
if version != "1.5.3":
    parser.error(f"需要 lv_font_conv 1.5.3，当前为 {version}")
characters = set()
for high in range(0xa1, 0xf8):
    for low in range(0xa1, 0xff):
        try:
            char = bytes([high, low]).decode("gb2312")
        except UnicodeDecodeError:
            continue
        if "\u3400" <= char <= "\u9fff": characters.add(char)
characters.update("，。！？（）【】《》、：；·—…")
source = ROOT / "firmware/managed_components/lvgl__lvgl/scripts/built_in_font/SourceHanSansSC-Normal.otf"
output = ROOT / "firmware/main/fonts/passport_radio.c"
with tempfile.TemporaryDirectory() as directory:
    generated = Path(directory) / output.name
    subprocess.run([converter, "--font", str(source), "--symbols", "".join(sorted(characters)),
                    "-r", "0x20-0x7e", "--size", "14", "--bpp", "1", "--no-compress", "--no-prefilter", "--no-kerning",
                    "--format", "lvgl", "--lv-include", "lvgl.h", "--lv-font-name", "passport_radio", "-o", str(generated)],check=True)
    text = generated.read_text()
    # 字符清单由本脚本定义，C 文件头只记录可迁移的生成入口。
    start = text.index(" ******************************************************************************/")
    text = "/* 14 px / 1 bpp；GB2312 汉字 + ASCII + 常见中文标点。\n * 由 tools/generate_radio_font.py（lv_font_conv 1.5.3）生成，遵循本目录 OFL.txt。\n */\n" + text[start+len(" ******************************************************************************/"):]
    text = "\n".join(line.rstrip() for line in text.splitlines()).rstrip()+"\n"
    if args.check:
        if output.read_text() != text:
            raise SystemExit("电台字库与生成规则不同，请重新生成并运行 make check-ui")
    else:
        output.write_text(text)
print(f"电台字库{'核对通过' if args.check else '已生成'}：{len(characters)} 个汉字和标点，另含 ASCII。")
