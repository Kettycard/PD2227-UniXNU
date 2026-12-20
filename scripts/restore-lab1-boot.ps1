param(
    [string]$Serial = "10AD7Z1Y2K003B3",
    [string]$Image = (Join-Path $PSScriptRoot "..\artifacts\backups\PD2227-Lab1-boot-restore.img")
)
fastboot -s $Serial flash boot_a $Image
if ($LASTEXITCODE -eq 0) {
    fastboot -s $Serial reboot
}
