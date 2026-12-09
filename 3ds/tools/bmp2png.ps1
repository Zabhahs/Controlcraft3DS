# Converts the render test's BMPs in tools/out to PNG (and optional upscaled copies).
param([string]$Dir = "$PSScriptRoot\out", [string]$ZoomDir = "", [int]$Zoom = 3)
Add-Type -AssemblyName System.Drawing
Get-ChildItem $Dir -Filter *.bmp | ForEach-Object {
    $bmp = New-Object System.Drawing.Bitmap $_.FullName
    $bmp.Save([IO.Path]::ChangeExtension($_.FullName, ".png"), [System.Drawing.Imaging.ImageFormat]::Png)
    if ($ZoomDir) {
        $big = New-Object System.Drawing.Bitmap ($bmp.Width * $Zoom), ($bmp.Height * $Zoom)
        $g = [System.Drawing.Graphics]::FromImage($big)
        $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::NearestNeighbor
        $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::Half
        $g.DrawImage($bmp, 0, 0, $big.Width, $big.Height)
        $g.Dispose()
        $big.Save((Join-Path $ZoomDir ($_.BaseName + ".png")), [System.Drawing.Imaging.ImageFormat]::Png)
        $big.Dispose()
    }
    $bmp.Dispose()
}
