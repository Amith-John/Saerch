# Draws Saerch's app and tray icons: a bold S (from a real typeface) with orange tips on a warm
# white tile, with orange glowing in from the top-right and bottom-left corners.
#   .\make-icons.ps1              -> preview sheet in build\icon-preview\saerch-icons.png
#   .\make-icons.ps1 -Apply F1    -> writes src\app.ico (typeface F1..F4) and src\tray-light.ico / tray-dark.ico
param([string]$Apply = "")
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
Add-Type -ReferencedAssemblies System.Drawing @'
using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Text;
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

    // ---- typefaces -----------------------------------------------------------------------------
    static FontFamily Family(string prefix) {
        foreach (var f in new InstalledFontCollection().Families)
            if (f.Name.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)) return f;
        return FontFamily.GenericSansSerif;
    }
    static void Face(string key, out FontFamily fam, out FontStyle style) {
        style = FontStyle.Regular;
        if (key == "F2") fam = Family("Bahnschrift SemiBold");
        else if (key == "F3") { fam = Family("Century Gothic"); style = FontStyle.Bold; }
        else if (key == "F4") fam = Family("Segoe UI Black");
        else fam = Family("Segoe UI Variable Display Semib");
    }
    public static string FaceName(string key) {
        FontFamily f; FontStyle s; Face(key, out f, out s);
        return f.Name + (s == FontStyle.Bold ? " Bold" : "");
    }
    // The S outline, scaled to `height` and centred on (cx, cy).
    static GraphicsPath GlyphS(string key, float height, float cx, float cy) {
        FontFamily fam; FontStyle style;
        Face(key, out fam, out style);
        var p = new GraphicsPath();
        p.AddString("S", fam, (int)style, 400f, new PointF(0, 0), StringFormat.GenericTypographic);
        var b = p.GetBounds();
        float sc = height / b.Height;
        var m = new Matrix();
        m.Translate(-(b.X + b.Width / 2), -(b.Y + b.Height / 2), MatrixOrder.Append);
        m.Scale(sc, sc, MatrixOrder.Append);
        m.Translate(cx, cy, MatrixOrder.Append);
        p.Transform(m);
        return p;
    }
    // Regions that catch the two ends of the S: past a slanted cut near the top-right and the
    // bottom-left. Coordinates are fractions of the glyph's bounding box.
    static Region Tips(RectangleF b) {
        Func<float, float, PointF> P = (fx, fy) => new PointF(b.X + b.Width * fx, b.Y + b.Height * fy);
        var top = new GraphicsPath();
        top.AddPolygon(new[] { P(0.62f, -0.1f), P(1.2f, -0.1f), P(1.2f, 0.47f), P(0.80f, 0.47f) });
        var bot = new GraphicsPath();
        bot.AddPolygon(new[] { P(0.38f, 1.1f), P(-0.2f, 1.1f), P(-0.2f, 0.53f), P(0.20f, 0.53f) });
        var r = new Region(top);
        r.Union(bot);
        return r;
    }
    static void PaintS(Graphics g, GraphicsPath s, Color body, bool shadow) {
        var b = s.GetBounds();
        if (shadow) {  // soft layered shadow below the letter
            for (int k = 1; k <= 4; k++) {
                using (var sh = (GraphicsPath)s.Clone()) {
                    var m = new Matrix(); m.Translate(0, 1.6f * k); sh.Transform(m);
                    using (var br = new SolidBrush(Color.FromArgb(18, 120, 50, 10))) g.FillPath(br, sh);
                }
            }
        }
        using (var br = new LinearGradientBrush(new PointF(0, b.Top), new PointF(0, b.Bottom),
                   Color.FromArgb(body.A, body.R + (255 - body.R) / 8, body.G + (255 - body.G) / 8, body.B + (255 - body.B) / 8), body))
            g.FillPath(br, s);
        var old = g.Clip;
        using (var tips = Tips(b)) {
            g.SetClip(tips, CombineMode.Intersect);
            using (var ob = new LinearGradientBrush(new PointF(b.Left, b.Top), new PointF(b.Right, b.Bottom), C("#FF8A3D"), C("#FF4A12")))
                g.FillPath(ob, s);
        }
        g.Clip = old;
    }

    // ---- the tile ------------------------------------------------------------------------------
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
    public static Bitmap App(string key, int size) {
        var big = new Bitmap(512, 512);
        using (var g = G(big)) {
            g.ScaleTransform(2, 2);  // draw on the 256 grid at 2x, then downsample
            var r = new RectangleF(14, 14, 228, 228);
            using (var tile = Round(r, 54)) {
                g.SetClip(tile);
                using (var b = new LinearGradientBrush(new PointF(14, 14), new PointF(242, 242), C("#FFFBF7"), C("#FFF2E8")))
                    g.FillRectangle(b, 0, 0, 256, 256);
                Glow(g, 250, 6, 175, C("#FF8A3D"), 205);
                Glow(g, 6, 250, 175, C("#FF8A3D"), 205);
                Glow(g, 250, 6, 80, C("#FF5A1F"), 110);
                Glow(g, 6, 250, 80, C("#FF5A1F"), 110);
                g.ResetClip();
                using (var pen = new Pen(Color.FromArgb(36, 140, 70, 20), 1.5f)) g.DrawPath(pen, tile);
            }
            using (var s = GlyphS(key, 150, 128, 128)) PaintS(g, s, C("#17171A"), true);
        }
        var bmp = new Bitmap(size, size);
        using (var g = G(bmp)) g.DrawImage(big, 0, 0, size, size);
        big.Dispose();
        return bmp;
    }

    // Tray: the S alone, white (dark taskbar) or near-black (light taskbar), with orange tips.
    public static Bitmap Tray(string key, int size, Color body) {
        var big = new Bitmap(size * 4, size * 4);
        using (var g = G(big)) using (var s = GlyphS(key, size * 4 * 0.94f, size * 2f, size * 2f)) PaintS(g, s, body, false);
        var b = new Bitmap(size, size);
        using (var g = G(b)) g.DrawImage(big, 0, 0, size, size);
        big.Dispose();
        return b;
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

if ($Apply) {
    $k = $Apply.ToUpper()
    $app = New-Object 'System.Collections.Generic.List[System.Drawing.Bitmap]'
    foreach ($s in 16, 20, 24, 32, 40, 48, 64, 128, 256) { $app.Add([SaerchIcons]::App($k, $s)) }
    [SaerchIcons]::WriteIco("$PSScriptRoot\src\app.ico", $app)
    foreach ($t in @(@('light', [System.Drawing.Color]::White), @('dark', [System.Drawing.Color]::FromArgb(255, 23, 23, 26)))) {
        $tray = New-Object 'System.Collections.Generic.List[System.Drawing.Bitmap]'
        foreach ($s in 16, 20, 24, 32, 40, 48) { $tray.Add([SaerchIcons]::Tray($k, $s, $t[1])) }
        [SaerchIcons]::WriteIco("$PSScriptRoot\src\tray-$($t[0]).ico", $tray)
    }
    "Wrote src\app.ico (${k}: $([SaerchIcons]::FaceName($k))), src\tray-light.ico, src\tray-dark.ico"
    return
}

$dir = "$PSScriptRoot\build\icon-preview"
New-Item -ItemType Directory -Force $dir | Out-Null
$sheet = New-Object System.Drawing.Bitmap 1240, 640
$g = [System.Drawing.Graphics]::FromImage($sheet)
$g.SmoothingMode = 'AntiAlias'; $g.TextRenderingHint = 'AntiAliasGridFit'
$g.Clear([System.Drawing.Color]::FromArgb(255, 22, 22, 24))
$g.FillRectangle((New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(255, 243, 243, 243))), 0, 470, 1240, 170)
$font = New-Object System.Drawing.Font('Segoe UI', 11)
$dk = [System.Drawing.Color]::FromArgb(255, 23, 23, 26)
$x = 24
foreach ($k in 'F1', 'F2', 'F3', 'F4') {
    $g.DrawImage([SaerchIcons]::App($k, 256), $x, 24, 256, 256)
    $g.DrawImage([SaerchIcons]::App($k, 48), $x, 296, 48, 48); $g.DrawImage([SaerchIcons]::App($k, 32), $x + 60, 304, 32, 32); $g.DrawImage([SaerchIcons]::App($k, 24), $x + 104, 308, 24, 24)
    $tx = $x + 150; foreach ($s in 16, 20, 24) { $g.DrawImage([SaerchIcons]::Tray($k, $s, [System.Drawing.Color]::White), $tx, 312, $s, $s); $tx += $s + 10 }
    $g.DrawString("$k  $([SaerchIcons]::FaceName($k))", $font, [System.Drawing.Brushes]::White, (New-Object System.Drawing.RectangleF $x, 360, 290, 60))
    $g.DrawImage([SaerchIcons]::App($k, 48), $x, 500, 48, 48); $g.DrawImage([SaerchIcons]::App($k, 24), $x + 60, 512, 24, 24)
    $tx = $x + 150; foreach ($s in 16, 20, 24) { $g.DrawImage([SaerchIcons]::Tray($k, $s, $dk), $tx, 512, $s, $s); $tx += $s + 10 }
    $x += 304
}
$sheet.Save("$dir\saerch-icons.png")
"Preview: $dir\saerch-icons.png"
