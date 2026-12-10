"""用固定转换器生成 40 px 数字子集，沿用 LVGL 内置字库的字形与基线。"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
OUTPUT = ROOT / "firmware/main/fonts/passport_numeric_40.c"
CHARACTERS = "0123456789%"
CONVERTER_VERSION = "1.5.3"


def bitmap_body(source):
    return re.search(r"uint8_t glyph_bitmap\[\] = \{(.*?)\n\};", source, re.S)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--converter", default="lv_font_conv")
    parser.add_argument("--check", action="store_true", help="重新生成并检查已提交的文件")
    args = parser.parse_args()
    converter = shutil.which(args.converter)
    if not converter:
        parser.error("找不到字体转换器，请按 fonts/README.md 安装固定版本")
    converter = str(Path(converter).resolve())
    version = subprocess.check_output([converter, "--version"], text=True).strip()
    if version != CONVERTER_VERSION:
        parser.error(f"需要 lv_font_conv {CONVERTER_VERSION}，当前为 {version}")
    assets = ROOT / "firmware/managed_components/lvgl__lvgl/scripts/built_in_font"
    with tempfile.TemporaryDirectory() as directory:
        generated = Path(directory) / OUTPUT.name
        subprocess.run([converter, "--no-compress", "--no-prefilter", "--bpp", "4",
                        "--size", "40", "--font", "Montserrat-Medium.ttf",
                        "--symbols", CHARACTERS, "--format", "lvgl", "--lv-include", "lvgl.h",
                        "--lv-font-name", "passport_numeric_40", "--force-fast-kern-format",
                        "--output", str(generated)], cwd=assets, check=True)
        source = generated.read_text()
        # FreeType 版本会令少量抗锯齿像素差一个灰阶，直接保留锁定 LVGL 的原位图。
        original = (assets.parent.parent / "src/font/lv_font_montserrat_40.c").read_text()
        pattern = r"(/\* U\+([0-9A-Fa-f]+)[^\n]*\*/)(.*?)(?=/\* U\+|\Z)"
        originals = {int(m[2], 16): m[3] for m in re.finditer(pattern, bitmap_body(original)[1], re.S)}
        def keep_bitmap(match):
            old = originals[int(match[2], 16)]
            if len(re.findall(r"0x[0-9a-f]+", old)) != len(re.findall(r"0x[0-9a-f]+", match[3])):
                raise RuntimeError("字框大小已变化，请核对 LVGL 与转换器版本")
            return match[1] + old
        block = bitmap_body(source)
        source = source[:block.start(1)] + re.sub(pattern, keep_bitmap, block[1], flags=re.S) + source[block.end(1):]
        # 子集的最大字框变小，行高和基线仍取原完整 Montserrat 40，保持既有布局。
        source, height = re.subn(r"\.line_height = \d+", ".line_height = 44", source)
        source, baseline = re.subn(r"\.base_line = \d+", ".base_line = 8", source)
        if height != 1 or baseline != 1:
            raise RuntimeError("转换器输出结构变化，请检查行高和基线处理")
        source = source.replace(str(generated), OUTPUT.name)
        source = "/* 由 tools/generate_numeric_font.py 生成；字符规则与检查见本目录 README.md。 */\n" + source
        source = "\n".join(line.rstrip() for line in source.splitlines()).rstrip() + "\n"
    if args.check:
        if OUTPUT.read_text() != source:
            raise SystemExit("40 px 数字子集与生成规则不同，请重新生成并运行 make check-ui")
        print("40 px 数字子集与固定生成规则一致。")
    else:
        OUTPUT.write_text(source)
        print(f"已生成 {OUTPUT.relative_to(ROOT)}，字符：{CHARACTERS}")


if __name__ == "__main__":
    main()
