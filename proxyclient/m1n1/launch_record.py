# SPDX-License-Identifier: MIT
"""Launch-contract record size negotiation (contract v2, m1n1 hv_launch_contract.h).

Pure helpers for M1N1Proxy.hv_launch_capture, kept free of serial/construct imports so the
host test can exercise them.  Every mismatch raises: the launcher never skips a checkpoint
because of a size question (only WOM1_ALLOW_LEGACY_LAUNCH_CONTRACT does that, for images
without the launch-contract opcodes).
"""
import struct

# record size -> contract version (struct hv_contract_snapshot)
RECORD_SIZES = {3480: 1, 5784: 2}
V1_SIZE = 3480
_HEADER = struct.Struct("<IHHIIII")
_MAGIC = 0x4A43314C


class LaunchRecordError(RuntimeError):
    pass


def record_size_from_probe(retval):
    """P_HV_LAUNCH_CAPTURE with size 0: a v2 image answers its record size; every image built
    before v2 answers 0 (its `args[3] == sizeof(...)` check fails first and nothing is
    captured, src/proxy.c).  Anything else is refused."""
    if retval == 0:
        return V1_SIZE
    if retval not in RECORD_SIZES:
        raise LaunchRecordError(
            f"launch contract: m1n1 reports a record size of {retval}, neither v1 (3480) nor v2 (5784)")
    return retval


def check_record(payload, size):
    """The captured record must have the probed size, the contract magic, and the version that
    size belongs to."""
    if payload is None or len(payload) != size:
        raise LaunchRecordError(
            f"launch contract: record of {None if payload is None else len(payload)} bytes, expected "
            f"{size} (the size probed for this proxy object; one proxy per m1n1 image)")
    magic, version, header_size, payload_size = _HEADER.unpack_from(payload)[:4]
    if magic != _MAGIC:
        raise LaunchRecordError("launch contract: bad record magic")
    if RECORD_SIZES[size] != version:
        raise LaunchRecordError(
            f"launch contract: header version {version} disagrees with record size {size} "
            f"(v{RECORD_SIZES[size]}); the record size is probed once per proxy object - if this "
            f"proxy was reused for another m1n1 image, create a new proxy for each image")
    if header_size != _HEADER.size or payload_size != size - header_size:
        raise LaunchRecordError("launch contract: record header length fields do not match its size")
    return payload
