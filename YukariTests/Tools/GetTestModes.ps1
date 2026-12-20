[CmdletBinding()]
param()

function New-TestMode($Driver, $Level, $Model, [switch]$Points)
{
    $Name = "$Driver-SM$Model"
    if ($Points) { $Name += '-NoDirectCompute' }
    [PSCustomObject]@{
        Name = $Name
        Driver = $Driver
        FeatureLevel = $Level
        DisableDirectCompute = $Points.IsPresent
    }
}

# Both the Test target and the Actions matrix consume this list.
$Modes = @(
    New-TestMode Yukari10 '10_0' '4.0'
    New-TestMode Yukari11 '10_0' '4.0'
    New-TestMode Yukari11 '11_0' '5.0'
    New-TestMode Yukari11 '10_0' '4.0' -Points
)
if ($Modes.Count -ne 4 -or @($Modes.Name | Sort-Object -Unique).Count -ne 4)
{
    throw 'Incomplete or duplicate test modes.'
}
$Modes
