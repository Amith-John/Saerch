# Draws Saerch's icons, design "G3 (Plain)": a blue rounded tile (navy at the bottom-left, bright
# blue at the top-right, with a soft light glow in that corner), a white six-armed asterisk and a
# cyan cursor underscore. The tray icon is the same mark as a plain "*_" glyph.
#   .\make-icons.ps1          -> preview sheet in build\icon-preview\saerch-icons.png
#   .\make-icons.ps1 -Apply   -> writes src\app.ico, src\tray-light.ico (white, for a dark taskbar)
#                                and src\tray-dark.ico (dark, for a light taskbar)
param([switch]$Apply)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
Add-Type -ReferencedAssemblies System.Drawing @'
using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.IO;
using System.Collections.Generic;

public static class SaerchIcons {
    static Color C(string h) { return ColorTranslator.FromHtml(h); }

    static GraphicsPath Round(RectangleF r, float rad) {
        var p = new GraphicsPath();
        float d = rad * 2;
        p.AddArc(r.X, r.Y, d, d, 180, 90);
        p.AddArc(r.Right - d, r.Y, d, d, 270, 90);
        p.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90);
        p.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
        p.CloseFigure();
        return p;
    }
    static Graphics G(Bitmap b) {
        var g = Graphics.FromImage(b);
        g.SmoothingMode = SmoothingMode.AntiAlias;
        g.PixelOffsetMode = PixelOffsetMode.HighQuality;
        g.InterpolationMode = InterpolationMode.HighQualityBicubic;
        g.CompositingQuality = CompositingQuality.HighQuality;
        g.Clear(Color.Transparent);
        return g;
    }
    static void Glow(Graphics g, float cx, float cy, float r, Color c, int alpha) {
        using (var gp = new GraphicsPath()) {
            gp.AddEllipse(cx - r, cy - r, 2 * r, 2 * r);
            using (var pb = new PathGradientBrush(gp)) {
                pb.CenterPoint = new PointF(cx, cy);
                pb.CenterColor = Color.FromArgb(alpha, c);
                pb.SurroundColors = new[] { Color.FromArgb(0, c) };
                g.FillPath(pb, gp);
            }
        }
    }
    // Six arms with round ends: three strokes through the centre at 90, 30 and 150 degrees.
    static void Asterisk(Graphics g, float cx, float cy, float arm, float width, Brush b) {
        using (var pen = new Pen(b, width)) {
            pen.StartCap = LineCap.Round; pen.EndCap = LineCap.Round;
            for (int i = 0; i < 3; i++) {
                double a = (90 + i * 60) * Math.PI / 180;
                float dx = (float)Math.Cos(a) * arm, dy = (float)Math.Sin(a) * arm;
                g.DrawLine(pen, cx - dx, cy - dy, cx + dx, cy + dy);
            }
        }
    }

    public static Bitmap App(int size) {
        var big = new Bitmap(512, 512);
        using (var g = G(big)) {
            g.ScaleTransform(2, 2);  // drawn on a 256 grid at 2x, then downsampled
            // Small sizes get a tile that fills more of the square and a bolder mark.
            bool small = size <= 24;
            var r = small ? new RectangleF(6, 6, 244, 244) : new RectangleF(14, 14, 228, 228);
            using (var tile = Round(r, small ? 50 : 54)) {
                g.SetClip(tile);
                using (var b = new LinearGradientBrush(new PointF(r.Left, r.Bottom), new PointF(r.Right, r.Top), C("#0B2A6B"), C("#2E8BFF")))
                    g.FillRectangle(b, 0, 0, 256, 256);
                Glow(g, 236, 24, 150, Color.White, 70);
                Glow(g, 236, 24, 60, Color.White, 60);
                g.ResetClip();
                using (var pen = new Pen(Color.FromArgb(70, 255, 255, 255), 2f)) g.DrawPath(pen, tile);
            }
            float cx = 112, cy = 112, arm = small ? 64 : 56, w = small ? 36 : 29;
            for (int k = 1; k <= 4; k++)  // soft shadow under the asterisk
                using (var sb = new SolidBrush(Color.FromArgb(16, 0, 10, 40))) Asterisk(g, cx, cy + 2.2f * k, arm, w, sb);
            using (var wb = new SolidBrush(Color.White)) Asterisk(g, cx, cy, arm, w, wb);
            // The cursor: a cyan rounded bar at the bottom-right, glowing.
            var cur = small ? new RectangleF(150, 174, 72, 30) : new RectangleF(156, 180, 60, 22);
            Glow(g, cur.X + cur.Width / 2, cur.Y + cur.Height / 2, 52, C("#3DD6FF"), 90);
            using (var p = Round(cur, cur.Height * 0.42f)) using (var cb = new SolidBrush(C("#3DD6FF"))) g.FillPath(cb, p);
        }
        var bmp = new Bitmap(size, size);
        using (var g = G(bmp)) g.DrawImage(big, 0, 0, size, size);
        big.Dispose();
        return bmp;
    }

    // Tray: "*_" in one colour, white on a dark taskbar or dark on a light one.
    public static Bitmap Tray(int size, Color body) {
        int k = 8;
        var big = new Bitmap(size * k, size * k);
        using (var g = G(big)) {
            g.ScaleTransform(size * k / 16f, size * k / 16f);  // a 16-unit grid
            using (var b = new SolidBrush(body)) {
                Asterisk(g, 6.2f, 6.6f, 4.9f, 2.5f, b);
                using (var p = Round(new RectangleF(9.6f, 12.2f, 5.9f, 2.5f), 1.2f)) g.FillPath(b, p);
            }
        }
        var bmp = new Bitmap(size, size);
        using (var g = G(bmp)) g.DrawImage(big, 0, 0, size, size);
        big.Dispose();
        return bmp;
    }

    public static void WriteIco(string path, List<Bitmap> imgs) {
        var pngs = new List<byte[]>();
        foreach (var im in imgs) using (var ms = new MemoryStream()) { im.Save(ms, System.Drawing.Imaging.ImageFormat.Png); pngs.Add(ms.ToArray()); }
        using (var fs = new FileStream(path, FileMode.Create))
        using (var w = new BinaryWriter(fs)) {
            w.Write((short)0); w.Write((short)1); w.Write((short)imgs.Count);
            int offset = 6 + 16 * imgs.Count;
            for (int i = 0; i < imgs.Count; i++) {
                int sz = imgs[i].Width;
                w.Write((byte)(sz >= 256 ? 0 : sz)); w.Write((byte)(sz >= 256 ? 0 : sz));
                w.Write((byte)0); w.Write((byte)0); w.Write((short)1); w.Write((short)32);
                w.Write(pngs[i].Length); w.Write(offset);
                offset += pngs[i].Length;
            }
            foreach (var p in pngs) w.Write(p);
        }
    }
}
'@

$white = [System.Drawing.Color]::White
$dark = [System.Drawing.Color]::FromArgb(255, 26, 26, 30)
if ($Apply) {
    $app = New-Object 'System.Collections.Generic.List[System.Drawing.Bitmap]'
    foreach ($s in 16, 20, 24, 32, 40, 48, 64, 96, 128, 256) { $app.Add([SaerchIcons]::App($s)) }
    [SaerchIcons]::WriteIco("$PSScriptRoot\src\app.ico", $app)
    foreach ($t in @(@('light', $white), @('dark', $dark))) {
        $tray = New-Object 'System.Collections.Generic.List[System.Drawing.Bitmap]'
        foreach ($s in 16, 20, 24, 32, 40, 48, 64) { $tray.Add([SaerchIcons]::Tray($s, $t[1])) }
        [SaerchIcons]::WriteIco("$PSScriptRoot\src\tray-$($t[0]).ico", $tray)
    }
    # PNGs for the README and the installer.
    New-Item -ItemType Directory -Force "$PSScriptRoot\assets" | Out-Null
    [SaerchIcons]::App(256).Save("$PSScriptRoot\assets\icon-256.png")
    "Wrote src\app.ico, src\tray-light.ico, src\tray-dark.ico and assets\icon-256.png"
    return
}

$dir = "$PSScriptRoot\build\icon-preview"
New-Item -ItemType Directory -Force $dir | Out-Null
$sheet = New-Object System.Drawing.Bitmap 760, 420
$g = [System.Drawing.Graphics]::FromImage($sheet)
$g.SmoothingMode = 'AntiAlias'
$g.Clear([System.Drawing.Color]::FromArgb(255, 32, 32, 32))
$g.FillRectangle((New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 243, 243, 243))), 380, 0, 380, 420)
foreach ($half in 0, 1) {
    $x0 = 24 + $half * 380
    $g.DrawImage([SaerchIcons]::App(256), $x0, 24, 256, 256)
    $x = $x0
    foreach ($s in 64, 48, 32, 24, 16) { $g.DrawImage([SaerchIcons]::App($s), $x, 300, $s, $s); $x += $s + 14 }
    $x = $x0
    $col = if ($half -eq 0) { $white } else { $dark }
    foreach ($s in 48, 32, 24, 20, 16) { $g.DrawImage([SaerchIcons]::Tray($s, $col), $x, 378 - $s / 2, $s, $s); $x += $s + 18 }
}
$sheet.Save("$dir\saerch-icons.png")
"Preview: $dir\saerch-icons.png"
