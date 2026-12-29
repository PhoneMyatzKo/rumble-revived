"""Shared loader for IOP modules (.irx): the loaded image as words and the import stubs."""
import struct

SIFCMD = {4: 'sceSifInitCmd', 5: 'sceSifExitCmd', 6: 'sceSifGetSreg', 7: 'sceSifSetSreg',
          8: 'sceSifSetCmdBuffer', 9: 'sceSifSetSysCmdBuffer', 10: 'sceSifAddCmdHandler',
          11: 'sceSifRemoveCmdHandler', 12: 'sceSifSendCmd', 13: 'isceSifSendCmd',
          14: 'sceSifInitRpc', 15: 'sceSifBindRpc', 16: 'sceSifCallRpc', 17: 'sceSifRegisterRpc'}
LIBSD = {2: 'sceSdQuit', 4: 'sceSdInit', 5: 'sceSdSetParam', 6: 'sceSdGetParam',
         7: 'sceSdSetSwitch', 8: 'sceSdGetSwitch', 9: 'sceSdSetAddr', 10: 'sceSdGetAddr',
         11: 'sceSdSetCoreAttr', 12: 'sceSdGetCoreAttr', 13: 'sceSdNote2Pitch',
         14: 'sceSdPitch2Note', 15: 'sceSdProcBatch', 16: 'sceSdProcBatchEx',
         17: 'sceSdVoiceTrans', 18: 'sceSdBlockTrans', 19: 'sceSdVoiceTransStatus',
         20: 'sceSdBlockTransStatus', 21: 'sceSdSetTransCallback', 22: 'sceSdSetIRQCallback',
         23: 'sceSdSetEffectAttr', 24: 'sceSdGetEffectAttr', 25: 'sceSdClearEffectWorkArea'}
THBASE = {4: 'CreateThread', 6: 'StartThread', 20: 'GetThreadId', 24: 'SleepThread',
          25: 'WakeupThread', 26: 'iWakeupThread', 33: 'DelayThread'}
KNOWN = {'sifcmd': SIFCMD, 'libsd': LIBSD, 'thbase': THBASE}


def load_irx(path):
    d = open(path, 'rb').read()
    assert d[:4] == b'\x7fELF'
    e_phoff, = struct.unpack_from('<I', d, 28)
    e_phnum, = struct.unpack_from('<H', d, 44)
    img = None
    for i in range(e_phnum):
        t, off, va, pa, fs, ms = struct.unpack_from('<6I', d, e_phoff + i * 32)
        if t == 1:
            img = bytes(d[off:off + fs]) + bytes(ms - fs)
    W = struct.unpack_from(f'<{len(img) // 4}I', img)
    stubs = {}
    i = 0
    while i < len(W) - 5:
        if W[i] == 0x41E00000 and W[i + 1] == 0:
            lib = img[4 * i + 12:4 * i + 20].split(b'\0')[0].decode()
            j = i + 5
            while j + 1 < len(W) and W[j] == 0x03E00008 and (W[j + 1] >> 16) == 0x2400:
                n = W[j + 1] & 0xffff
                stubs[4 * j] = (lib, n, KNOWN.get(lib, {}).get(n, f'{lib}_{n}'))
                j += 2
            i = j
        else:
            i += 1
    return dict(img=img, W=W, stubs=stubs)
