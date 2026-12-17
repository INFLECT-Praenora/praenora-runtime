"""read_href: the bytes that the href of a model names, checked against its sha256.

The Python twin of the C++ helper praenora/sdk/href.hpp: the same forms, limits, order of checks,
status codes and reasons, tested against the same cases (tests/fixtures/hrefs/cases.json). An href
is a path relative to the run's work root (directories.work_root of the create document) or a
data: URI (docs/specs/protocol.md, "Documents and schemas").
"""

import base64
import hashlib
import os
import re
import stat
import urllib.parse

from . import Error, Status

# The most bytes read_href returns unless it is given another limit: 64 MiB.
MAX_BYTES = 64 << 20

_SHOWN = 64
# Control characters, U+0000 to U+001F and U+007F, as a message shows them.
_CONTROLS = {code: "?" for code in [*range(0x20), 0x7F]}
_CHUNK = 1 << 16
_SURROGATE = re.compile("[\ud800-\udfff]")
_SHA256 = re.compile("[0-9a-f]{64}")
_BASE64 = re.compile("[A-Za-z0-9+/]*")
_BAD_PERCENT = re.compile("%(?![0-9A-Fa-f]{2})")
_FIRST_SEGMENT_CHARACTER = re.compile("[\\\\\x00:]")
_SEGMENT_CHARACTER = re.compile("[\\\\\x00]")
_CHARACTER_REASONS = {
    "\\": "a '\\'",
    "\x00": "a U+0000",
    ":": "a ':' in the first segment, as in a URI scheme or a drive",
}


def _form_error(href):
    """Why href is of neither form, or None when it is a relative path or a data: URI.

    The rule is that of the schemas of pmp.model-set and pmp.candidate-set, U+0000 in a relative
    path and a line break (U+000A, U+000D) anywhere among it, checked over the whole href: the
    runtime's validator matches a pattern only up to a string's first U+0000. A lone surrogate (not
    Unicode text) is refused anywhere. Lengths: a segment of a relative path at most 255 bytes of
    its UTF-8, the whole path at most 4096 characters (code points), the media type and parameters
    of a data: URI at most 256 bytes of UTF-8.
    """
    if not href:
        return "it is empty"
    # isascii() is a flag of the str: a long base64 data: URI is not scanned.
    if not href.isascii() and _SURROGATE.search(href):
        return "a lone surrogate, which is not Unicode text"
    if "\n" in href or "\r" in href:
        return "a line break"
    if href.startswith("data:"):
        comma = href.find(",", 5)
        if comma < 0:
            return "a data: URI without a ','"
        media = href[5:comma]
        if len(media) > 256 or len(media.encode("utf-8")) > 256:
            return "the media type and parameters of a data: URI are longer than 256 bytes"
        return None
    if href[0] == "/":
        return "an absolute path"
    if len(href) > 4096:
        return "a path longer than 4096 characters"
    for index, segment in enumerate(href.split("/")):
        if not segment:
            return "an empty segment"
        if segment in (".", ".."):
            return "a segment '.' or '..'"
        if len(segment.encode("utf-8")) > 255:
            return "a segment longer than 255 bytes"
        found = (_FIRST_SEGMENT_CHARACTER if index == 0 else _SEGMENT_CHARACTER).search(segment)
        if found:
            return _CHARACTER_REASONS[found.group()]
    return None


def _shown(href):
    """href as a message shows it, as the C++ helper does: whole up to 64 bytes of UTF-8, else its
    first 64 bytes or fewer, ending before a character that would be cut, and "..."; each control
    character (U+0000 to U+001F, U+007F, one byte each) as "?", and a lone surrogate as its
    escape."""
    # The first 64 bytes lie within the first 64 characters, and a 65th makes more than 64 bytes.
    text = href[:_SHOWN + 1]
    if not text.isascii():
        text = text.encode("utf-8", "backslashreplace").decode("utf-8")
    encoded = text.encode("utf-8")
    if len(href) <= _SHOWN and len(encoded) <= _SHOWN:
        return text.translate(_CONTROLS)
    # A cut character is an incomplete sequence at the end, which "ignore" drops.
    return encoded[:_SHOWN].decode("utf-8", "ignore").translate(_CONTROLS) + "..."


def _error(code, reason, href):
    return Error(code, "read_href: %s: '%s'" % (reason, _shown(href)))


def _too_large(size, max_bytes, href):
    return _error(Status.RESOURCE_EXHAUSTED,
                  "%d bytes, more than the limit of %d" % (size, max_bytes), href)


def _decode_data_uri(href, max_bytes):
    """The bytes of a data: URI whose form _form_error accepted. The whole data is checked before
    its size, so a URI that does not decode is DATA_INVALID whatever its size, and nothing is
    decoded beyond max_bytes."""
    comma = href.find(",")
    media = href[5:comma]
    data = href[comma + 1:]
    tail = media[-7:]
    if tail.isascii() and tail.lower() == ";base64":
        if len(data) % 4:
            raise _error(Status.DATA_INVALID,
                         "base64 whose length is not a multiple of 4 in a data: URI", href)
        padding = 2 if data.endswith("==") else 1 if data.endswith("=") else 0
        if not _BASE64.fullmatch(data, 0, len(data) - padding):
            raise _error(Status.DATA_INVALID, "a character that is not base64 in a data: URI",
                         href)
        size = len(data) // 4 * 3 - padding
        if size > max_bytes:
            raise _too_large(size, max_bytes, href)
        # Unused bits of the last character are ignored, as RFC 4648 permits and the C++ helper
        # does.
        return base64.b64decode(data, validate=True)
    if _BAD_PERCENT.search(data):
        raise _error(Status.DATA_INVALID,
                     "a '%' without two hexadecimal digits after it in a data: URI", href)
    encoded = data.encode("utf-8")
    size = len(encoded) - 2 * data.count("%")
    if size > max_bytes:
        raise _too_large(size, max_bytes, href)
    return urllib.parse.unquote_to_bytes(encoded)


def _read_file(href, work_root, max_bytes):
    """The bytes of the file <work_root>/<href>, href a relative path that _form_error
    accepted."""
    path = os.path.join(work_root, href)
    try:
        status = os.stat(path)
    except (FileNotFoundError, NotADirectoryError):
        raise _error(Status.NOT_FOUND, "no such file", href) from None
    except OSError as error:
        raise _error(Status.IO_ERROR,
                     "the file cannot be read (%s)" % (error.strerror or error), href) from None
    if not stat.S_ISREG(status.st_mode):
        raise _error(Status.IO_ERROR, "not a regular file", href)
    if status.st_size > max_bytes:
        raise _too_large(status.st_size, max_bytes, href)
    try:
        file = open(path, "rb")
    except OSError:
        raise _error(Status.IO_ERROR, "the file cannot be opened", href) from None
    with file:
        try:
            # The size os.stat gave in one read, then what a file that grew since holds, never
            # more than max_bytes in all.
            chunks = [file.read(status.st_size)]
            total = len(chunks[0])
            while True:
                chunk = file.read(_CHUNK)
                if not chunk:
                    break
                total += len(chunk)
                if total > max_bytes:
                    raise _too_large(total, max_bytes, href)
                chunks.append(chunk)
        except OSError:
            raise _error(Status.IO_ERROR, "the file cannot be read", href) from None
    return chunks[0] if len(chunks) == 1 else b"".join(chunks)


def read_href(href, sha256, work_root, max_bytes=MAX_BYTES):
    """The bytes that href yields, a data: URI decoded or the file <work_root>/<href> read whole
    (symbolic links followed), after checking that their SHA-256 is sha256.

    href and sha256 are str; work_root is a str or a path-like object (directories["work_root"]
    of the create document); max_bytes is an int, 64 MiB by default. Raises Error with
      - Status.INVALID_ARGUMENT: an href that is neither a relative path nor a data: URI, or a
        sha256 that is not 64 lower-case hexadecimal digits;
      - Status.DATA_INVALID: a data: URI whose base64 or percent escapes do not decode, or bytes
        whose SHA-256 is not sha256;
      - Status.RESOURCE_EXHAUSTED: more than max_bytes bytes;
      - Status.NOT_FOUND: no such file;
      - Status.IO_ERROR: not a regular file, or one that cannot be read.
    The message is "read_href: <reason>: '<href>'", an href longer than 64 bytes of UTF-8
    shortened to at most its first 64, ending on a whole character, and "...", with each control
    character (U+0000 to U+001F, U+007F) shown as "?". An href, a sha256 or a work_root of another
    type, or a max_bytes that is not an int (a bool is refused), raises TypeError, a negative
    max_bytes ValueError.
    """
    if not isinstance(href, str):
        raise TypeError("read_href: href must be a str, not %s" % type(href).__name__)
    if not isinstance(sha256, str):
        raise TypeError("read_href: sha256 must be a str, not %s" % type(sha256).__name__)
    root = os.fspath(work_root)
    if not isinstance(root, str):
        raise TypeError("read_href: work_root must be a str or a path-like object of a str, not "
                        "%s" % type(work_root).__name__)
    if isinstance(max_bytes, bool) or not isinstance(max_bytes, int):
        raise TypeError("read_href: max_bytes must be an int, not %s" % type(max_bytes).__name__)
    if max_bytes < 0:
        raise ValueError("read_href: max_bytes must not be negative")
    form = _form_error(href)
    if form is not None:
        raise _error(Status.INVALID_ARGUMENT, "not a relative path or a data: URI (%s)" % form,
                     href)
    if not _SHA256.fullmatch(sha256):
        raise _error(Status.INVALID_ARGUMENT,
                     "the sha256 is not 64 lower-case hexadecimal digits", href)
    if href.startswith("data:"):
        data = _decode_data_uri(href, max_bytes)
    else:
        data = _read_file(href, root, max_bytes)
    digest = hashlib.sha256(data).hexdigest()
    if digest != sha256:
        raise _error(Status.DATA_INVALID,
                     "the SHA-256 of its bytes is %s, not the sha256 %s" % (digest, sha256), href)
    return data
