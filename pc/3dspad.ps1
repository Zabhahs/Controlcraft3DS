# 3DSPad (PC side) - turns input streamed from the 3DS into keyboard and mouse input.
#
#   .\3dspad.ps1 -Ip 192.168.1.50
#
# -StickSpeed  C-stick look speed (pixels per frame at full tilt)
# -TouchSpeed  mouse pixels per touchscreen pixel when dragging the stylus
# -InvertY     flip vertical look
# -DryRun      print what would be pressed instead of pressing it

param(
    [string]$Ip,
    [int]$Port = 8889,
    [double]$StickSpeed = 22,
    [double]$TouchSpeed = 3,
    [switch]$InvertY,
    [switch]$DryRun
)

# ---- Button mapping (Minecraft Java defaults). Edit freely. -------------------
# Actions:  key:<name>   mouse:left|right|middle   wheel:up|down
# Key names: A-Z, 0-9, SPACE SHIFT CTRL ALT ESC TAB ENTER F1-F12 UP DOWN LEFT RIGHT
$Bindings = @{
    CPAD_UP     = 'key:W'          # circle pad = walk
    CPAD_DOWN   = 'key:S'
    CPAD_LEFT   = 'key:A'
    CPAD_RIGHT  = 'key:D'
    CPAD_FULL   = 'key:CTRL'       # circle pad pushed all the way forward = sprint
    A           = 'key:SPACE'      # jump
    B           = 'key:SHIFT'      # sneak
    X           = 'key:E'          # inventory
    Y           = 'key:Q'          # drop item
    R           = 'mouse:left'     # attack / mine
    L           = 'mouse:right'    # use / place
    ZR          = 'wheel:down'     # next hotbar slot
    ZL          = 'wheel:up'       # previous hotbar slot
    DUP         = 'key:F5'         # change perspective
    DDOWN       = 'key:F'          # swap to off hand
    DLEFT       = 'key:CTRL'       # sprint (hold)
    DRIGHT      = 'mouse:middle'   # pick block
    START       = 'key:ESC'        # pause menu
    SELECT      = 'key:TAB'        # player list
}
# The C-stick and dragging on the touchscreen both move the mouse (look around /
# move the cursor in menus).
# -------------------------------------------------------------------------------

if (-not $Ip) { $Ip = Read-Host "IP address shown on the 3DS" }

if (-not ('Pad3DS' -as [type])) {
Add-Type -TypeDefinition @'
using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Text;

public class Pad3DS
{
    [StructLayout(LayoutKind.Sequential)]
    struct MOUSEINPUT { public int dx; public int dy; public uint mouseData; public uint dwFlags; public uint time; public IntPtr extra; }
    [StructLayout(LayoutKind.Sequential)]
    struct KEYBDINPUT { public ushort wVk; public ushort wScan; public uint dwFlags; public uint time; public IntPtr extra; }
    [StructLayout(LayoutKind.Explicit)]
    struct InputUnion { [FieldOffset(0)] public MOUSEINPUT mi; [FieldOffset(0)] public KEYBDINPUT ki; }
    [StructLayout(LayoutKind.Sequential)]
    struct INPUT { public uint type; public InputUnion u; }

    [DllImport("user32.dll", SetLastError = true)]
    static extern uint SendInput(uint count, INPUT[] inputs, int size);
    [DllImport("user32.dll")]
    static extern uint MapVirtualKey(uint code, uint mapType);

    const uint KEYEVENTF_EXTENDED = 1, KEYEVENTF_KEYUP = 2, KEYEVENTF_SCANCODE = 8;
    const uint MOUSE_MOVE = 1, MOUSE_WHEEL = 0x800;

    class Action
    {
        public string Label;
        public int Kind;          // 0 key, 1 mouse button, 2 wheel
        public ushort Scan; public bool Extended;
        public uint DownFlag, UpFlag;
        public int Wheel;
    }

    // Bit positions in the 3DS key mask. 16 is our own "circle pad fully forward".
    static readonly Dictionary<string, int> Bits = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase) {
        {"A",0},{"B",1},{"SELECT",2},{"START",3},{"DRIGHT",4},{"DLEFT",5},{"DUP",6},{"DDOWN",7},
        {"R",8},{"L",9},{"X",10},{"Y",11},{"ZL",14},{"ZR",15},{"CPAD_FULL",16},
        {"CPAD_RIGHT",28},{"CPAD_LEFT",29},{"CPAD_UP",30},{"CPAD_DOWN",31}
    };
    const uint RealButtons = 0xCFFF;   // bits the 3DS reports that we pass straight through
    const int TouchBit = 20;

    const int CpadDeadzone = 45, CpadFull = 135;
    const int StickDeadzone = 12, StickMax = 140;

    readonly Action[] actions = new Action[32];
    readonly Dictionary<string, int> held = new Dictionary<string, int>();
    readonly Socket sock;
    readonly IPAddress target;
    readonly EndPoint targetEp;
    readonly byte[] hello = Encoding.ASCII.GetBytes("3DSH");
    readonly byte[] buf = new byte[64];
    readonly Stopwatch clock = Stopwatch.StartNew();
    readonly double stickSpeed, touchSpeed;
    readonly bool invertY, dryRun;

    long lastHello = -10000, lastPacket = -10000;
    bool connected;
    uint prevMask;
    bool prevTouch; int prevTx, prevTy;
    double remX, remY;
    int stickX, stickY;
    long lastTick;

    public Pad3DS(string ip, int port, IDictionary bindings, double stickSpeed, double touchSpeed, bool invertY, bool dryRun)
    {
        this.stickSpeed = stickSpeed; this.touchSpeed = touchSpeed;
        this.invertY = invertY; this.dryRun = dryRun;
        target = IPAddress.Parse(ip);
        targetEp = new IPEndPoint(target, port);
        foreach (DictionaryEntry e in bindings)
        {
            string name = e.Key.ToString();
            if (!Bits.ContainsKey(name)) throw new ArgumentException("Unknown 3DS button: " + name);
            actions[Bits[name]] = Parse(e.Value.ToString());
        }
        sock = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp);
        sock.Bind(new IPEndPoint(IPAddress.Any, 0));
        sock.ReceiveTimeout = 100;
    }

    static Action Parse(string spec)
    {
        string[] p = spec.Split(':');
        if (p.Length != 2) throw new ArgumentException("Bad action: " + spec);
        string kind = p[0].Trim().ToLowerInvariant(), arg = p[1].Trim().ToUpperInvariant();
        Action a = new Action(); a.Label = kind + ":" + arg;
        if (kind == "mouse")
        {
            a.Kind = 1;
            if (arg == "LEFT") { a.DownFlag = 2; a.UpFlag = 4; }
            else if (arg == "RIGHT") { a.DownFlag = 8; a.UpFlag = 0x10; }
            else if (arg == "MIDDLE") { a.DownFlag = 0x20; a.UpFlag = 0x40; }
            else throw new ArgumentException("Bad mouse button: " + spec);
        }
        else if (kind == "wheel")
        {
            a.Kind = 2;
            if (arg == "UP") a.Wheel = 120; else if (arg == "DOWN") a.Wheel = -120;
            else throw new ArgumentException("Bad wheel direction: " + spec);
        }
        else if (kind == "key")
        {
            uint vk;
            int fn;
            if (arg.Length == 1 && char.IsLetterOrDigit(arg[0])) vk = arg[0];
            else if (arg == "SPACE") vk = 0x20;
            else if (arg == "SHIFT") vk = 0xA0;
            else if (arg == "CTRL") vk = 0xA2;
            else if (arg == "ALT") vk = 0xA4;
            else if (arg == "ESC") vk = 0x1B;
            else if (arg == "TAB") vk = 0x09;
            else if (arg == "ENTER") vk = 0x0D;
            else if (arg == "LEFT") { vk = 0x25; a.Extended = true; }
            else if (arg == "UP") { vk = 0x26; a.Extended = true; }
            else if (arg == "RIGHT") { vk = 0x27; a.Extended = true; }
            else if (arg == "DOWN") { vk = 0x28; a.Extended = true; }
            else if (arg.Length >= 2 && arg[0] == 'F' && int.TryParse(arg.Substring(1), out fn) && fn >= 1 && fn <= 12) vk = (uint)(0x6F + fn);
            else throw new ArgumentException("Unknown key: " + spec);
            a.Scan = (ushort)MapVirtualKey(vk, 0);
        }
        else throw new ArgumentException("Bad action: " + spec);
        return a;
    }

    void Send(INPUT i)
    {
        SendInput(1, new INPUT[] { i }, Marshal.SizeOf(typeof(INPUT)));
    }

    void Emit(Action a, bool down)
    {
        if (dryRun) { Console.WriteLine("  " + a.Label + (a.Kind == 2 ? "" : (down ? " down" : " up"))); return; }
        INPUT i = new INPUT();
        if (a.Kind == 0)
        {
            i.type = 1;
            i.u.ki.wScan = a.Scan;
            i.u.ki.dwFlags = KEYEVENTF_SCANCODE | (down ? 0 : KEYEVENTF_KEYUP) | (a.Extended ? KEYEVENTF_EXTENDED : 0);
        }
        else if (a.Kind == 1) { i.type = 0; i.u.mi.dwFlags = down ? a.DownFlag : a.UpFlag; }
        else { i.type = 0; i.u.mi.dwFlags = MOUSE_WHEEL; i.u.mi.mouseData = unchecked((uint)a.Wheel); }
        Send(i);
    }

    // Two buttons may share one key, so keys are reference counted.
    void Press(Action a)
    {
        if (a.Kind == 2) { Emit(a, true); return; }
        int n; held.TryGetValue(a.Label, out n);
        held[a.Label] = n + 1;
        if (n == 0) Emit(a, true);
    }

    void Release(Action a)
    {
        if (a.Kind == 2) return;
        int n; held.TryGetValue(a.Label, out n);
        if (n <= 0) return;
        held[a.Label] = n - 1;
        if (n == 1) Emit(a, false);
    }

    public void ReleaseAll()
    {
        for (int b = 0; b < 32; b++)
            if (actions[b] != null && (prevMask & (1u << b)) != 0) Release(actions[b]);
        prevMask = 0; prevTouch = false; remX = remY = 0; stickX = stickY = 0;
    }

    void MoveMouse(double dx, double dy)
    {
        remX += dx; remY += dy;
        int ix = (int)remX, iy = (int)remY;
        if (ix == 0 && iy == 0) return;
        remX -= ix; remY -= iy;
        if (dryRun) { Console.WriteLine("  mouse move " + ix + "," + iy); return; }
        INPUT i = new INPUT();
        i.type = 0; i.u.mi.dx = ix; i.u.mi.dy = iy; i.u.mi.dwFlags = MOUSE_MOVE;
        Send(i);
    }

    void Handle()
    {
        uint keys = BitConverter.ToUInt32(buf, 4);
        int cx = BitConverter.ToInt16(buf, 8), cy = BitConverter.ToInt16(buf, 10);
        int sx = BitConverter.ToInt16(buf, 12), sy = BitConverter.ToInt16(buf, 14);
        int tx = BitConverter.ToUInt16(buf, 16), ty = BitConverter.ToUInt16(buf, 18);

        uint mask = keys & RealButtons;
        if (cx > CpadDeadzone) mask |= 1u << 28;
        if (cx < -CpadDeadzone) mask |= 1u << 29;
        if (cy > CpadDeadzone) mask |= 1u << 30;
        if (cy < -CpadDeadzone) mask |= 1u << 31;
        if (cy > CpadFull) mask |= 1u << 16;

        uint changed = mask ^ prevMask;
        for (int b = 0; b < 32 && changed != 0; b++)
        {
            uint bit = 1u << b;
            if ((changed & bit) == 0 || actions[b] == null) continue;
            if ((mask & bit) != 0) Press(actions[b]); else Release(actions[b]);
        }
        prevMask = mask;

        stickX = sx; stickY = sy;       // applied over time by TickStick

        bool touch = (keys & (1u << TouchBit)) != 0;
        if (touch && prevTouch)
            MoveMouse((tx - prevTx) * touchSpeed, (ty - prevTy) * touchSpeed * (invertY ? -1 : 1));
        prevTouch = touch; prevTx = tx; prevTy = ty;
    }

    // The 3DS only sends when something changes, so a held C-stick has to keep
    // turning the camera from the last known position.
    void TickStick(long now)
    {
        double frames = (now - lastTick) / 16.667;
        lastTick = now;
        double len = Math.Sqrt((double)stickX * stickX + (double)stickY * stickY);
        if (len <= StickDeadzone) return;
        double f = Math.Min(1.0, (len - StickDeadzone) / (StickMax - StickDeadzone));
        double speed = Math.Pow(f, 1.5) * stickSpeed * frames;
        double dy = -stickY / len * speed;      // stick up = look up
        MoveMouse(stickX / len * speed, invertY ? -dy : dy);
    }

    // Handles at most one packet. Returns whether the 3DS is currently streaming.
    public bool Step()
    {
        long now = clock.ElapsedMilliseconds;
        if (now - lastHello >= 1000)
        {
            try { sock.SendTo(hello, targetEp); } catch (SocketException) { }
            lastHello = now;
        }

        int n = 0;
        EndPoint from = new IPEndPoint(IPAddress.Any, 0);
        try { if (sock.Poll(8000, SelectMode.SelectRead)) n = sock.ReceiveFrom(buf, ref from); }
        catch (SocketException) { System.Threading.Thread.Sleep(20); }

        now = clock.ElapsedMilliseconds;
        if (n >= 20 && buf[0] == '3' && buf[1] == 'D' && buf[2] == 'S' && buf[3] == 'P'
            && ((IPEndPoint)from).Address.Equals(target))
        {
            lastPacket = now;
            if (!connected) { connected = true; lastTick = now; }
            Handle();
        }
        else if (connected && now - lastPacket > 600)
        {
            connected = false;
            ReleaseAll();       // never leave a key stuck down if the 3DS drops out
        }
        if (connected) TickStick(now);
        return connected;
    }

    public void Close()
    {
        ReleaseAll();
        sock.Close();
    }
}
'@
}

$pad = New-Object Pad3DS($Ip, $Port, $Bindings, $StickSpeed, $TouchSpeed, [bool]$InvertY, [bool]$DryRun)
Write-Host "3DSPad -> ${Ip}:$Port   (Ctrl+C to quit)"
if ($DryRun) { Write-Host "Dry run: nothing is actually pressed." }
Write-Host "Waiting for the 3DS..."
try {
    $was = $false
    while ($true) {     # each Step waits at most 8 ms for a packet
        $now = $pad.Step()
        if ($now -ne $was) {
            if ($now) { Write-Host "Connected. Go play." -ForegroundColor Green }
            else { Write-Host "Lost the 3DS, waiting..." -ForegroundColor Yellow }
            $was = $now
        }
    }
}
finally {
    $pad.Close()
}
