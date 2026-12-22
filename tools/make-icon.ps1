# 将透明 PNG 封装为多尺寸 Windows 图标，保留原图和透明通道。
param([string]$Source = "$PSScriptRoot\..\icon.png", [string]$Output = "$PSScriptRoot\..\src\rkm.ico")
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$src = [Drawing.Bitmap]::FromFile((Resolve-Path -LiteralPath $Source).Path)
$stream = [IO.MemoryStream]::new()
$writer = [IO.BinaryWriter]::new($stream)
try {
    if ($src.Width -ne $src.Height) { throw 'Expected a square icon.png' }
    $sizes = 16,20,24,32,40,48,64,96,128,256
    $writer.Write([uint16]0)
    $writer.Write([uint16]1)
    $writer.Write([uint16]$sizes.Count)
    $offset = 6 + 16 * $sizes.Count
    foreach ($size in $sizes) {
        $bitmap = [Drawing.Bitmap]::new($size,$size,[Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $graphics = [Drawing.Graphics]::FromImage($bitmap)
        $png = [IO.MemoryStream]::new()
        try {
            $graphics.InterpolationMode = [Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
            $graphics.PixelOffsetMode = [Drawing.Drawing2D.PixelOffsetMode]::Half
            $graphics.DrawImage($src,0,0,$size,$size)
            $bitmap.Save($png,[Drawing.Imaging.ImageFormat]::Png)
            $writer.Write([byte]($size % 256))
            $writer.Write([byte]($size % 256))
            $writer.Write([uint16]0)
            $writer.Write([uint16]1)
            $writer.Write([uint16]32)
            $writer.Write([uint32]$png.Length)
            $writer.Write([uint32]$offset)
            $next = $stream.Position
            $stream.Position = $offset
            $writer.Write($png.ToArray())
            $offset = $stream.Position
            $stream.Position = $next
        } finally {
            $png.Dispose()
            $graphics.Dispose()
            $bitmap.Dispose()
        }
    }
    [IO.File]::WriteAllBytes($Output,$stream.ToArray())
} finally {
    $writer.Dispose()
    $stream.Dispose()
    $src.Dispose()
}
