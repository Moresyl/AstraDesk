# Only for the QA instance. Notify its window without changing the Windows lock state.
if (!('AstraTestWindow' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class AstraTestWindow {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string cls, string title);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern IntPtr SendMessageTimeout(IntPtr hwnd, uint msg, UIntPtr wParam, IntPtr lParam, uint flags, uint timeout, out UIntPtr result);
    public static void Notify(uint pid, int session, uint change) {
        IntPtr hwnd = IntPtr.Zero;
        uint owner;
        while ((hwnd = FindWindowEx(IntPtr.Zero, hwnd, "AstraDeskMainWindow", null)) != IntPtr.Zero) {
            GetWindowThreadProcessId(hwnd, out owner);
            if (owner != pid) continue;
            UIntPtr result;
            if (SendMessageTimeout(hwnd, 0x02B1, (UIntPtr)change, (IntPtr)session, 2, 3000, out result) == IntPtr.Zero)
                throw new Exception("Test window timed out");
            return;
        }
        throw new Exception("Test window not found");
    }
}
'@
}
