"""Transfer the MCU-generated BMP without host decoding."""
from mosaico_dump_common import dump_main


if __name__ == "__main__":
    dump_main("preview-dump", "OFT_IMAGE", "preview", "-real-frame.bmp")
