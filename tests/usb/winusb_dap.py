#!/usr/bin/env python3
"""Minimal WinUSB access to the CMSIS-DAP interface (Windows, no extra deps).

pyusb/libusb cannot open this composite device on Windows (the CDC interfaces
are owned by usbser), but the DAP interface is bound to WinUSB by its WCID
descriptors. This module opens that interface device path directly through
SetupAPI + WinUSB and exposes the same transfer() shape as the pyusb path.
"""

import ctypes
import ctypes.wintypes as wt
import os

DEBUG = bool(os.environ.get("WL_USB_DEBUG"))

GUID_DAP = "{CDB3B5AD-293B-4663-AA36-1AAE46463776}"

DIGCF_PRESENT = 0x02
DIGCF_DEVICEINTERFACE = 0x10
ERROR_INSUFFICIENT_BUFFER = 122
ERROR_NO_MORE_ITEMS = 259

GENERIC_READ = 0x80000000
GENERIC_WRITE = 0x40000000
FILE_SHARE_READ = 0x00000001
FILE_SHARE_WRITE = 0x00000002
OPEN_EXISTING = 3
FILE_ATTRIBUTE_NORMAL = 0x80
FILE_FLAG_OVERLAPPED = 0x40000000

PIPE_TRANSFER_TIMEOUT = 0x0B
AUTO_CLEAR_STALL = 0x02

INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value


class OVERLAPPED(ctypes.Structure):
    _fields_ = [
        ("Internal", ctypes.c_void_p),
        ("InternalHigh", ctypes.c_void_p),
        ("Offset", wt.DWORD),
        ("OffsetHigh", wt.DWORD),
        ("hEvent", ctypes.c_void_p),
    ]


ERROR_IO_PENDING = 997


class GUID(ctypes.Structure):
    _fields_ = [
        ("Data1", ctypes.c_ulong),
        ("Data2", ctypes.c_ushort),
        ("Data3", ctypes.c_ushort),
        ("Data4", ctypes.c_ubyte * 8),
    ]


class SP_DEVICE_INTERFACE_DATA(ctypes.Structure):
    _fields_ = [
        ("cbSize", wt.DWORD),
        ("InterfaceClassGuid", GUID),
        ("Flags", wt.DWORD),
        ("Reserved", ctypes.c_void_p),
    ]


class USB_INTERFACE_DESCRIPTOR(ctypes.Structure):
    _fields_ = [
        ("bLength", ctypes.c_ubyte),
        ("bDescriptorType", ctypes.c_ubyte),
        ("bInterfaceNumber", ctypes.c_ubyte),
        ("bAlternateSetting", ctypes.c_ubyte),
        ("bNumEndpoints", ctypes.c_ubyte),
        ("bInterfaceClass", ctypes.c_ubyte),
        ("bInterfaceSubClass", ctypes.c_ubyte),
        ("bInterfaceProtocol", ctypes.c_ubyte),
        ("iInterface", ctypes.c_ubyte),
    ]


class WINUSB_PIPE_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("MaximumPacketSize", ctypes.c_ushort),
        ("PipeId", ctypes.c_ubyte),
        ("PipeType", ctypes.c_ubyte),
        ("bInterval", ctypes.c_ubyte),
    ]


def _guid(text):
    g = GUID()
    ctypes.windll.ole32.CLSIDFromString(ctypes.c_wchar_p(text), ctypes.byref(g))
    return g


class WinUsbDap:
    def __init__(self, timeout_ms=1500):
        self.setupapi = ctypes.WinDLL("setupapi", use_last_error=True)
        self.winusb = ctypes.WinDLL("winusb", use_last_error=True)
        self.kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)

        self.setupapi.SetupDiGetClassDevsW.restype = ctypes.c_void_p
        self.setupapi.SetupDiGetClassDevsW.argtypes = [
            ctypes.POINTER(GUID), wt.LPCWSTR, wt.HWND, wt.DWORD]
        self.setupapi.SetupDiEnumDeviceInterfaces.argtypes = [
            ctypes.c_void_p, ctypes.c_void_p, ctypes.POINTER(GUID),
            wt.DWORD, ctypes.POINTER(SP_DEVICE_INTERFACE_DATA)]
        self.setupapi.SetupDiGetDeviceInterfaceDetailW.argtypes = [
            ctypes.c_void_p, ctypes.POINTER(SP_DEVICE_INTERFACE_DATA),
            ctypes.c_void_p, wt.DWORD, ctypes.POINTER(wt.DWORD),
            ctypes.c_void_p]
        self.setupapi.SetupDiDestroyDeviceInfoList.argtypes = [ctypes.c_void_p]

        self.kernel32.CreateFileW.restype = ctypes.c_void_p
        self.kernel32.CreateFileW.argtypes = [
            wt.LPCWSTR, wt.DWORD, wt.DWORD, ctypes.c_void_p, wt.DWORD,
            wt.DWORD, ctypes.c_void_p]

        self.winusb.WinUsb_Initialize.argtypes = [
            ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
        self.winusb.WinUsb_QueryInterfaceSettings.argtypes = [
            ctypes.c_void_p, ctypes.c_ubyte,
            ctypes.POINTER(USB_INTERFACE_DESCRIPTOR)]
        self.winusb.WinUsb_QueryPipe.argtypes = [
            ctypes.c_void_p, ctypes.c_ubyte, ctypes.c_ubyte, ctypes.c_void_p]
        self.winusb.WinUsb_SetPipePolicy.argtypes = [
            ctypes.c_void_p, ctypes.c_ubyte, wt.DWORD, wt.DWORD,
            ctypes.c_void_p]
        self.winusb.WinUsb_WritePipe.argtypes = [
            ctypes.c_void_p, ctypes.c_ubyte, ctypes.c_void_p, wt.DWORD,
            ctypes.POINTER(wt.DWORD), ctypes.c_void_p]
        self.winusb.WinUsb_ReadPipe.argtypes = [
            ctypes.c_void_p, ctypes.c_ubyte, ctypes.c_void_p, wt.DWORD,
            ctypes.POINTER(wt.DWORD), ctypes.c_void_p]
        self.winusb.WinUsb_Free.argtypes = [ctypes.c_void_p]

        self.kernel32.CreateEventW.restype = ctypes.c_void_p
        self.kernel32.CreateEventW.argtypes = [
            ctypes.c_void_p, wt.BOOL, wt.BOOL, wt.LPCWSTR]
        self.kernel32.WaitForSingleObject.argtypes = [
            ctypes.c_void_p, wt.DWORD]
        self.kernel32.GetOverlappedResult.argtypes = [
            ctypes.c_void_p, ctypes.POINTER(OVERLAPPED),
            ctypes.POINTER(wt.DWORD), wt.BOOL]
        self.kernel32.CancelIoEx.argtypes = [
            ctypes.c_void_p, ctypes.POINTER(OVERLAPPED)]
        self.kernel32.CloseHandle.argtypes = [ctypes.c_void_p]

        self.handle = None
        self.iface = self._open(timeout_ms)

    def _open(self, timeout_ms):
        guid = _guid(GUID_DAP)
        devs = self.setupapi.SetupDiGetClassDevsW(
            ctypes.byref(guid), None, None,
            DIGCF_PRESENT | DIGCF_DEVICEINTERFACE)
        if devs in (None, INVALID_HANDLE_VALUE):
            raise RuntimeError("SetupDiGetClassDevs failed")

        path = None
        try:
            did = SP_DEVICE_INTERFACE_DATA()
            did.cbSize = ctypes.sizeof(did)
            for index in range(16):
                if not self.setupapi.SetupDiEnumDeviceInterfaces(
                        devs, None, ctypes.byref(guid), index,
                        ctypes.byref(did)):
                    break
                need = wt.DWORD()
                self.setupapi.SetupDiGetDeviceInterfaceDetailW(
                    devs, ctypes.byref(did), None, 0, ctypes.byref(need),
                    None)
                if ctypes.get_last_error() != ERROR_INSUFFICIENT_BUFFER:
                    continue
                buf = ctypes.create_string_buffer(need.value)
                ctypes.memmove(buf, b"\x08\x00\x00\x00", 4)
                if self.setupapi.SetupDiGetDeviceInterfaceDetailW(
                        devs, ctypes.byref(did), buf, need.value,
                        ctypes.byref(need), None):
                    path = ctypes.wstring_at(ctypes.addressof(buf) + 4)
                    break
        finally:
            self.setupapi.SetupDiDestroyDeviceInfoList(devs)

        if path is None:
            raise RuntimeError("CMSIS-DAP interface not found")

        handle = self.kernel32.CreateFileW(
            path, GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, None, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, None)
        if handle in (None, INVALID_HANDLE_VALUE):
            raise RuntimeError("cannot open CMSIS-DAP interface")
        self.handle = handle

        iface = ctypes.c_void_p()
        if not self.winusb.WinUsb_Initialize(handle, ctypes.byref(iface)):
            raise RuntimeError("WinUsb_Initialize failed")

        settings = USB_INTERFACE_DESCRIPTOR()
        if not self.winusb.WinUsb_QueryInterfaceSettings(
                iface, 0, ctypes.byref(settings)):
            raise RuntimeError("WinUsb_QueryInterfaceSettings failed")

        out_pipe = in_pipe = None
        for i in range(settings.bNumEndpoints):
            raw = ctypes.create_string_buffer(16)
            ok = self.winusb.WinUsb_QueryPipe(iface, 0, i, raw)
            pipe_id = raw.raw[2]
            if DEBUG:
                print("  pipe %d ok=%s id=0x%02x raw=%s" %
                      (i, ok, pipe_id, raw.raw[:8].hex()))
            if not ok:
                continue
            if pipe_id & 0x80:
                in_pipe = pipe_id
            else:
                out_pipe = pipe_id
        if out_pipe is None or in_pipe is None:
            # The generic libwdi winusb.sys build reports pipe IDs as 0 in
            # WINUSB_PIPE_INFORMATION; the endpoints are fixed by firmware.
            out_pipe = 0x07
            in_pipe = 0x8D
            if DEBUG:
                print("  using firmware endpoint defaults")

        self.out_pipe = out_pipe
        self.in_pipe = in_pipe

        t = wt.ULONG(timeout_ms)
        self.winusb.WinUsb_SetPipePolicy(
            iface, in_pipe, PIPE_TRANSFER_TIMEOUT, ctypes.sizeof(t),
            ctypes.byref(t))
        self.winusb.WinUsb_SetPipePolicy(
            iface, out_pipe, PIPE_TRANSFER_TIMEOUT, ctypes.sizeof(t),
            ctypes.byref(t))
        return iface

    def _pipe_io(self, is_write, pipe, data, length, timeout_ms):
        event = self.kernel32.CreateEventW(None, True, False, None)
        ov = OVERLAPPED()
        ov.hEvent = event
        buf = ctypes.create_string_buffer(bytes(data) if is_write else b"",
                                          length if not is_write else
                                          max(len(data), 1))
        if is_write:
            ok = self.winusb.WinUsb_WritePipe(
                self.iface, pipe, buf, length, None, ctypes.byref(ov))
        else:
            ok = self.winusb.WinUsb_ReadPipe(
                self.iface, pipe, buf, length, None, ctypes.byref(ov))
        err = ctypes.get_last_error()
        if not ok:
            if err != ERROR_IO_PENDING:
                self.kernel32.CloseHandle(event)
                raise RuntimeError("WinUsb pipe error %d" % err)
            if self.kernel32.WaitForSingleObject(event, timeout_ms) != 0:
                self.kernel32.CancelIoEx(self.handle, ctypes.byref(ov))
                # Wait for the cancelled request to finish before the
                # OVERLAPPED and its buffers go out of scope.
                got_cancel = wt.DWORD()
                self.kernel32.GetOverlappedResult(
                    self.handle, ctypes.byref(ov),
                    ctypes.byref(got_cancel), True)
                self.kernel32.CloseHandle(event)
                raise RuntimeError("WinUsb transfer timeout")
        got = wt.DWORD()
        result = self.kernel32.GetOverlappedResult(
            self.handle, ctypes.byref(ov), ctypes.byref(got), False)
        err = ctypes.get_last_error()
        self.kernel32.CloseHandle(event)
        if not result:
            raise RuntimeError("WinUsb overlapped error %d" % err)
        if DEBUG:
            print("  pipe 0x%02x %s -> %d bytes" %
                  (pipe, "out" if is_write else "in", got.value))
        return buf.raw[:got.value]

    def transfer(self, req, timeout=1500):
        self._pipe_io(True, self.out_pipe, req, len(req), timeout)
        return self._pipe_io(False, self.in_pipe, b"", 64, timeout)

    def close(self):
        if self.iface is not None:
            self.winusb.WinUsb_Free(self.iface)
            self.iface = None
        if self.handle is not None:
            self.kernel32.CloseHandle(self.handle)
            self.handle = None
