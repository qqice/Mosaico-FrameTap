"""Transfer the MCU-captured H.264 sample without host decoding."""
from mosaico_dump_common import dump_main


if __name__ == "__main__":
    dump_main("sample-dump", "OFT_SAMPLE", "benchmarks", "-sample.h264")
