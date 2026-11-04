"""Load the pinned package DLL and create/release its validator, without a shader or GPU."""
import argparse
import ctypes
import hashlib
import json
from pathlib import Path
import uuid

SDK_SHA = '95ac1bb413178c4596f49498e912c270f8f343282b63840f174cbf5154ad1557'


def verify(path):
    path = path.resolve(strict=True)
    repo = Path(__file__).resolve().parents[2]
    if not path.is_relative_to((repo / 'build').resolve()):
        raise ValueError('Only an isolated package beneath this checkout build is accepted.')
    if hashlib.sha256(path.read_bytes()).hexdigest() != SDK_SHA:
        raise ValueError('Unexpected DLL identity.')
    guid_type = ctypes.c_ubyte * 16
    clsid = guid_type.from_buffer_copy(uuid.UUID('8ca3e215-f728-4cf3-8cdd-88af917587a1').bytes_le)
    iid = guid_type.from_buffer_copy(uuid.UUID('a6e82bd2-1fd7-4826-9811-2857e797f49a').bytes_le)
    library = ctypes.WinDLL(str(path))
    create = library.DxcCreateInstance
    create.argtypes = [ctypes.POINTER(guid_type), ctypes.POINTER(guid_type), ctypes.POINTER(ctypes.c_void_p)]
    create.restype = ctypes.c_long
    validator = ctypes.c_void_p()
    status = create(ctypes.byref(clsid), ctypes.byref(iid), ctypes.byref(validator))
    if status != 0 or not validator.value:
        raise RuntimeError(f'Validator creation failed: HRESULT {status:#x}')
    vtable = ctypes.cast(validator, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
    release = ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(vtable[2])
    references = release(validator)
    return dict(dllSha256=SDK_SHA, loaded=True, validatorCreated=True,
                createHresult=status, referencesAfterRelease=references,
                scope='No shader compilation/validation, GPU use, application profile or network operation.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('dll', type=Path)
    args = parser.parse_args()
    print(json.dumps(verify(args.dll)), flush=True)
