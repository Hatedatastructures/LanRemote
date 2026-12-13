# MSAA access for the Flutter view of an explicitly identified test process.
if ('FlutterAccessibility' -as [type]) {
    if (![FlutterAccessibility].GetMethod('SendKey')) { throw 'Start a fresh PowerShell session to load the source MSAA helper.' }
    return
}
Add-Type -AssemblyName Accessibility
$Compiler = @{ ReferencedAssemblies = @([Accessibility.IAccessible].Assembly.Location) }
if ($PSVersionTable.PSEdition -eq 'Core') {
    # Roslyn requires the explicit generic collections reference with desktop Accessibility.dll.
    $Compiler.ReferencedAssemblies += 'System.Collections.dll'
    $Compiler.CompilerOptions = '/nowarn:1701'
}
Add-Type @Compiler -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using Accessibility;

public static class FlutterAccessibility {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string cls, string name);
    [DllImport("user32.dll")]
    static extern uint GetWindowThreadProcessId(IntPtr window, out uint pid);
    [DllImport("oleacc.dll")]
    static extern int AccessibleObjectFromWindow(IntPtr window, uint objectId, ref Guid guid,
        [MarshalAs(UnmanagedType.Interface)] out IAccessible result);
    [DllImport("oleacc.dll")]
    static extern int AccessibleChildren(IAccessible node, int start, int count,
        [Out, MarshalAs(UnmanagedType.LPArray, SizeParamIndex=2)] object[] children, out int found);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")]
    static extern uint MapVirtualKey(uint key, uint map);
    [StructLayout(LayoutKind.Sequential)]
    struct Point { public int X, Y; }
    [StructLayout(LayoutKind.Sequential)]
    struct Rectangle { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")]
    static extern bool ScreenToClient(IntPtr window, ref Point point);
    [DllImport("user32.dll")]
    static extern bool GetClientRect(IntPtr window, out Rectangle rectangle);

    public sealed class Node {
        readonly IAccessible owner;
        readonly object id;
        public Node(IAccessible value, object child) { owner = value; id = child; }
        public string Name { get { try { return owner.get_accName(id); } catch (COMException) { return null; } } }
        public string Value { get { try { return owner.get_accValue(id); } catch (COMException) { return null; } } }
        public string Action { get { try { return owner.get_accDefaultAction(id); } catch (COMException) { return null; } } }
        public int Role { get { try { return Convert.ToInt32(owner.get_accRole(id)); } catch (COMException) { return 0; } } }
        public int Flags { get { try { return Convert.ToInt32(owner.get_accState(id)); } catch (COMException) { return 0; } } }
        public void Press() { owner.accDoDefaultAction(id); }
        public void Focus() { owner.accSelect(1, id); }
        public void Edit(string value) { owner.set_accValue(id, value); }
        public void Click(IntPtr parent, int pid) {
            var view = View(parent, pid);
            int x, y, width, height;
            owner.accLocation(out x, out y, out width, out height, id);
            var point = new Point { X=x + width/2, Y=y + height/2 };
            Rectangle bounds;
            if (width <= 0 || height <= 0 || !ScreenToClient(view, ref point) || !GetClientRect(view, out bounds) ||
                point.X < 0 || point.Y < 0 || point.X >= bounds.Right || point.Y >= bounds.Bottom)
                throw new InvalidOperationException("The accessibility target is outside the owned view.");
            var packed = new IntPtr((point.Y << 16) | (point.X & 0xffff));
            if (!PostMessage(view, 0x0200, IntPtr.Zero, packed) ||
                !PostMessage(view, 0x0201, new IntPtr(1), packed) ||
                !PostMessage(view, 0x0202, IntPtr.Zero, packed))
                throw new InvalidOperationException("Could not click the owned edit.");
        }
    }

    static IntPtr View(IntPtr parent, int pid) {
        uint parentPid;
        GetWindowThreadProcessId(parent, out parentPid);
        if (parentPid != (uint)pid) throw new InvalidOperationException("The parent window is not owned by this test process.");
        var view = FindWindowEx(parent, IntPtr.Zero, "FLUTTERVIEW", null);
        uint viewPid;
        GetWindowThreadProcessId(view, out viewPid);
        if (view == IntPtr.Zero || viewPid != (uint)pid) throw new InvalidOperationException("Could not find the owned Flutter view.");
        return view;
    }
    public static Node[] Read(IntPtr parent, int pid) {
        IAccessible root;
        var iid = typeof(IAccessible).GUID;
        var view = View(parent, pid);
        var result = AccessibleObjectFromWindow(view, unchecked((uint)-4), ref iid, out root);
        var records = new List<Node>();
        if (result >= 0 && root != null) ReadNode(root, records, 0);
        return records.ToArray();
    }
    static void ReadNode(IAccessible owner, List<Node> records, int depth) {
        if (depth > 20 || records.Count >= 1500) return;
        records.Add(new Node(owner, 0));
        int count;
        try { count = Math.Min(owner.accChildCount, 300); } catch (COMException) { return; }
        if (count <= 0) return;
        var children = new object[count];
        int actual;
        if (AccessibleChildren(owner, 0, count, children, out actual) < 0) return;
        for (int i = 0; i < actual; i++) {
            var element = children[i] as IAccessible;
            if (element != null) ReadNode(element, records, depth + 1);
            else if (children[i] != null) records.Add(new Node(owner, children[i]));
        }
    }
    public static void Type(IntPtr parent, int pid, string value) {
        var view = View(parent, pid);
        foreach (char c in value)
            if (!PostMessage(view, 0x0102, new IntPtr(c), new IntPtr(1)))
                throw new InvalidOperationException("Could not send a character to the owned Flutter view.");
    }
    public static void SendKey(IntPtr parent, int pid, int key) {
        var view = View(parent, pid);
        int scan = 1 | ((int)MapVirtualKey((uint)key, 0) << 16);
        if (key == 0x23) scan |= 1 << 24;
        if (!PostMessage(view, 0x100, (IntPtr)key, (IntPtr)scan) ||
            !PostMessage(view, 0x101, (IntPtr)key, (IntPtr)(scan | unchecked((int)0xc0000000))))
            throw new InvalidOperationException("Could not post a key to the owned Flutter view.");
    }
}
'@
