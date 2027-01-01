$translations = @{}
if ((Get-UICulture).TwoLetterISOLanguageName -eq 'fr') {
    $translations = Import-PowerShellDataFile -LiteralPath "$PSScriptRoot\fr.psd1"
}

function Get-Message([string]$Text) {
    if ($translations.ContainsKey($Text)) { return $translations[$Text] }
    return $Text
}
