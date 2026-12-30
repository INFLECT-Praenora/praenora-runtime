"""Writes the store zarr-python/ beside this file with zarr-python, one array for each codec, layout
and form of it that the provider tensorstore reads (tests/contract/tensorstore_provider_test.cpp).

No test runs this script: the store is a fixture, written once with zarr-python 3.3.0 of the Python
environment. Run it with an interpreter that has zarr, on a little-endian machine:

    python3 tests/fixtures/stores/write_zarr_python.py
"""

import pathlib
import shutil

import numpy
import zarr
from zarr import codecs

# The shapes of the arrays. Blosc only copies a chunk as small as the first one.
SMALL = (2, 3)
LARGE = (16, 32)

LITTLE = codecs.BytesCodec(endian="little")
ZSTD = codecs.ZstdCodec(level=3)
INDEX = [LITTLE, codecs.Crc32cCodec()]


def blosc(cname, shuffle):
    return codecs.BloscCodec(cname=cname, clevel=5, shuffle=shuffle, typesize=8, blocksize=0)


def values(shape):
    """What an array of `shape` holds; the test computes it too."""
    return numpy.arange(numpy.prod(shape), dtype="float64").reshape(shape) * 1.5 - 2


def shards(inner, location):
    return codecs.ShardingCodec(
        chunk_shape=(1, 3), codecs=inner, index_codecs=INDEX, index_location=location)


ARRAYS = {
    "bytes-big": [codecs.BytesCodec(endian="big")],
    "bytes-little": [LITTLE],
    "crc32c": [LITTLE, codecs.Crc32cCodec()],
    "gzip": [LITTLE, codecs.GzipCodec(level=6)],
    "zstd": [LITTLE, ZSTD],
    "zstd-checksum": [LITTLE, codecs.ZstdCodec(level=3, checksum=True)],
    "blosc-blosclz": [LITTLE, blosc("blosclz", "noshuffle")],
    "blosc-lz4": [LITTLE, blosc("lz4", "shuffle")],
    "blosc-lz4hc": [LITTLE, blosc("lz4hc", "bitshuffle")],
    "blosc-zlib": [LITTLE, blosc("zlib", "shuffle")],
    "blosc-zstd": [LITTLE, blosc("zstd", "bitshuffle")],
    "transpose": [codecs.TransposeCodec(order=(1, 0)), LITTLE],
    "all-in-a-row": [codecs.TransposeCodec(order=(1, 0)), codecs.BytesCodec(endian="big"),
                     blosc("lz4", "shuffle"), codecs.Crc32cCodec()],
    "compressed-twice": [LITTLE, codecs.GzipCodec(level=6), ZSTD],
    "shards-index-end": [shards([LITTLE, ZSTD], "end")],
    "shards-index-start": [shards([codecs.TransposeCodec(order=(1, 0)), LITTLE, ZSTD], "start")],
}


def main():
    directory = pathlib.Path(__file__).resolve().parent / "zarr-python"
    shutil.rmtree(directory, ignore_errors=True)
    group = zarr.create_group(directory, zarr_format=3, attributes={"written_by": "zarr-python"})
    for name, pipeline in ARRAYS.items():
        with_blosc = any(isinstance(codec, codecs.BloscCodec) for codec in pipeline)
        shape = LARGE if with_blosc else SMALL
        array = zarr.create(
            store=group.store, path=name, shape=shape, chunks=shape, dtype="float64",
            zarr_format=3, codecs=pipeline, fill_value=float("nan"), dimension_names=("t", "x"),
            attributes={"units": "mM"})
        array[...] = values(shape)
        # The third byte of a Blosc chunk holds its flags; the second bit of them says that the
        # data were only copied.
        if with_blosc and (directory / name / "c/0/0").read_bytes()[2] & 2:
            raise SystemExit(f"{name}: Blosc did not compress the chunk")
    zarr.consolidate_metadata(group.store)


if __name__ == "__main__":
    main()
