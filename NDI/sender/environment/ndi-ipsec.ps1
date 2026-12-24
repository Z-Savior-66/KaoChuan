param(
    [ValidateSet('Apply','Verify','Remove','Status','Validate')][string]$Action='Verify',
    [Parameter(Mandatory=$true)][string]$Peer,
    [ValidateSet('Sender','Receiver')][string]$Role='Sender',
    [Parameter(Mandatory=$true)][string]$SenderPath
)
$ErrorActionPreference='Stop'
$policyName='Apotheosis-NDI-IPsec'
$authName='Apotheosis-NDI-PSK'
$cryptoName='Apotheosis-NDI-AES256'
$prefix='Apotheosis-NDI-'
$resultPath=Join-Path $PSScriptRoot 'ipsec-last-result.txt'
$actionResultPath=Join-Path $PSScriptRoot ('ipsec-'+$Action.ToLowerInvariant()+'-result.txt')
$stage='Validate input'
function WriteResult([string]$message) {
    $message | Set-Content -LiteralPath $actionResultPath -Encoding UTF8
    $message | Set-Content -LiteralPath $resultPath -Encoding UTF8
}
function SafeDetail([string]$message) {
    # Only exception messages are accepted here, never CIM objects or invocation
    # dumps. Remove known secrets and long hex values before recording anything.
    foreach($secret in @($sharedKey,$stored.Key)) {
        if($secret) { $message=$message.Replace([string]$secret,'[redacted]') }
    }
    $message=[regex]::Replace($message,'(?i)\b[0-9a-f]{64,}\b','[redacted]')
    $message=[regex]::Replace($message,'(?i)(pre[- ]?shared[- ]?key|PSK)\s*[:=]\s*[^\r\n,;}]*','$1=[redacted]')
    if($message.Length -gt 2048) { $message=$message.Substring(0,2048) }
    $message
}
function Require($condition,[string]$message) { if(-not $condition) { throw $message } }
function ToIPv4([uint64]$number) { '{0}.{1}.{2}.{3}' -f (($number -shr 24) -band 255),(($number -shr 16) -band 255),(($number -shr 8) -band 255),($number -band 255) }
function OtherAddresses([string]$address) {
    $octets=([Net.IPAddress]::Parse($address)).GetAddressBytes()
    [uint64]$number=([uint64]$octets[0] -shl 24) -bor ([uint64]$octets[1] -shl 16) -bor ([uint64]$octets[2] -shl 8) -bor [uint64]$octets[3]
    # NetSecurity rejects ::/0 even though the COM property setter accepts it.
    # Allow IPv4 loopback for the SDK's local discovery/registration service.
    # External traffic still only permits the encrypted peer; multicast remains
    # blocked. Divide the complement around both the peer and 127.0.0.0/8.
    [uint64]$loopbackStart=2130706432
    [uint64]$loopbackEnd=2147483647
    $allowed=@([pscustomobject]@{Start=$number;End=$number},[pscustomobject]@{Start=$loopbackStart;End=$loopbackEnd}) | Sort-Object Start
    [uint64]$cursor=0
    foreach($region in $allowed) {
        if($cursor -lt $region.Start) { (ToIPv4 $cursor)+'-'+(ToIPv4 ($region.Start-1)) }
        $cursor=$region.End+1
    }
    if($cursor -le 4294967295) { (ToIPv4 $cursor)+'-255.255.255.255' }
    '::/1'; '8000::/1'
}
function CanonicalAddresses($addresses) {
    # Firewall providers may return IPv4 CIDRs as dotted subnet masks. Compare
    # normalized prefixes so a harmless formatting change does not reject the
    # policy, while broader or missing address restrictions still fail closed.
    foreach($entry in $addresses) {
        $range=([string]$entry).Split('-')
        if($range.Count -eq 2) {
            ([Net.IPAddress]::Parse($range[0])).ToString().ToLowerInvariant()+'-'+([Net.IPAddress]::Parse($range[1])).ToString().ToLowerInvariant()
            continue
        }
        Require ($range.Count -eq 1) 'Unexpected address range format.'
        $parts=([string]$entry).Split('/')
        Require ($parts.Count -ge 1 -and $parts.Count -le 2) 'Unexpected address restriction format.'
        $ip=[Net.IPAddress]::Parse($parts[0])
        if($parts.Count -eq 1) {
            $hostLength=if($ip.AddressFamily -eq [Net.Sockets.AddressFamily]::InterNetwork) {32} else {128}
            $ip.ToString().ToLowerInvariant()+'/'+$hostLength
            continue
        }
        $length=0
        if($parts[1].Contains('.')) {
            Require ($ip.AddressFamily -eq [Net.Sockets.AddressFamily]::InterNetwork) 'Invalid subnet mask family.'
            $zeroSeen=$false
            foreach($octet in ([Net.IPAddress]::Parse($parts[1])).GetAddressBytes()) {
                for($bit=7;$bit -ge 0;$bit--) {
                    if($octet -band (1 -shl $bit)) {
                        Require (-not $zeroSeen) 'Noncontiguous subnet mask.'
                        $length++
                    } else { $zeroSeen=$true }
                }
            }
        } else {
            Require ([int]::TryParse($parts[1],[ref]$length)) 'Invalid prefix length.'
        }
        $maxLength=if($ip.AddressFamily -eq [Net.Sockets.AddressFamily]::InterNetwork) {32} else {128}
        Require ($length -ge 1 -and $length -le $maxLength) 'Unexpected prefix length.'
        $ip.ToString().ToLowerInvariant()+'/'+$length
    }
}
function InstallSenderRestrictions {
    # Receiver configuration never applies restrictions to its helper EXE.
    if($Role -ne 'Sender') { return }
    [string[]]$blocked=@(OtherAddresses $Peer)
    foreach($direction in @('Inbound','Outbound')) {
        $script:stage="Restrict sender $direction traffic to peer"
        $null=New-NetFirewallRule -PolicyStore PersistentStore -Name "$prefix$direction-OtherPeers" -DisplayName "Apotheosis NDI $direction peer restriction" -Direction $direction -Action Block -Program $SenderPath -RemoteAddress $blocked -Profile Any
    }
}
function ClearOurPolicy {
    Get-NetIPsecRule -PolicyStore PersistentStore -Name $policyName -ErrorAction SilentlyContinue | Remove-NetIPsecRule
    Get-NetFirewallRule -PolicyStore PersistentStore -Name "$prefix*" -ErrorAction SilentlyContinue | Remove-NetFirewallRule
    Get-NetIPsecPhase1AuthSet -PolicyStore PersistentStore -Name $authName -ErrorAction SilentlyContinue | Remove-NetIPsecPhase1AuthSet
    Get-NetIPsecQuickModeCryptoSet -PolicyStore PersistentStore -Name $cryptoName -ErrorAction SilentlyContinue | Remove-NetIPsecQuickModeCryptoSet
}
function VerifyPolicy {
    # Enumerate before selecting: -Name emits a cryptic CIM error for a missing
    # rule. Enumeration still propagates genuine provider/permission failures.
    $rule=Get-NetIPsecRule -PolicyStore ActiveStore | Where-Object { $_.Name -eq $policyName }
    Require ($null -ne $rule) 'Encryption is not configured. Click Configure / Update encryption. If Apply failed, see environment/ipsec-apply-result.txt for the original failure.'
    Require (@(Get-NetFirewallProfile | Where-Object { -not $_.Enabled }).Count -eq 0) 'Windows Firewall must be enabled on all profiles.'
    Require ($rule.Enabled -eq 'True' -and $rule.InboundSecurity -eq 'Require' -and $rule.OutboundSecurity -eq 'Require') 'Mandatory inbound/outbound IPsec rule missing.'
    Require ($rule.Mode -eq 'Transport' -and $rule.KeyModule -eq 'IKEv1') 'Unexpected IPsec mode or authentication module.'
    $address=$rule | Get-NetFirewallAddressFilter
    # NetSecurity's RemoteAddress ScriptProperty unwraps a single address into
    # a string. Index only after materializing an array, or [0] is its first
    # character. Also accept equivalent /32 and dotted host-mask formatting.
    $remote=@(CanonicalAddresses @($address.RemoteAddress))
    Require ($remote.Count -eq 1 -and $remote[0] -eq ($Peer+'/32')) "IPsec rule peer does not match the UI. Expected: $Peer/32; actual: $($remote -join ', ')."
    Require ($rule.Phase1AuthSet -eq $authName -and $rule.QuickModeCryptoSet -eq $cryptoName) 'Unexpected IPsec authentication or encryption suite.'
    $suite=Get-NetIPsecQuickModeCryptoSet -PolicyStore ActiveStore -Name $cryptoName
    Require (@($suite.Proposal).Count -eq 1 -and $suite.Proposal[0].Encapsulation -eq 'ESP' -and $suite.Proposal[0].Encryption -eq 'AES256' -and $suite.Proposal[0].ESPHash -eq 'SHA256') 'AES256/SHA256 ESP suite missing.'
    $auth=Get-NetIPsecPhase1AuthSet -PolicyStore ActiveStore -Name $authName
    Require (@($auth.Proposal).Count -eq 1 -and $auth.Proposal[0].AuthenticationMethod -eq 'PreSharedKey') 'Shared-key authentication missing.'
    $stored=Get-ItemProperty 'HKCU:\Software\Apotheosis\NdiSender'
    Require ($stored.AppliedPeer -eq $Peer -and $stored.AppliedRole -eq $Role -and $stored.AppliedKey -eq $stored.Key) 'IP or key changed: configure encryption again.'
    if($Role -eq 'Sender') {
        foreach($direction in @('Inbound','Outbound')) {
            $block=Get-NetFirewallRule -PolicyStore ActiveStore -Name "$prefix$direction-OtherPeers"
            Require ($block.Enabled -eq 'True' -and $block.Action -eq 'Block' -and $block.Direction -eq $direction) 'Sender network restriction missing.'
            $program=$block | Get-NetFirewallApplicationFilter
            Require ([IO.Path]::GetFullPath($program.Program) -eq [IO.Path]::GetFullPath($SenderPath)) 'Sender moved: configure encryption again.'
            $filter=$block | Get-NetFirewallAddressFilter
            $expected=@(CanonicalAddresses (OtherAddresses $Peer) | Sort-Object)
            $actual=@(CanonicalAddresses $filter.RemoteAddress | Sort-Object)
            Require (@(Compare-Object $expected $actual).Count -eq 0) ("Sender $direction peer restriction differs from the current configuration.`r`nRule: $prefix$direction-OtherPeers`r`nExpected: $($expected -join ', ')`r`nActual: $($actual -join ', ')`r`nKeep the peer and shared key unchanged, then click Configure / Update sender encryption. If Apply still fails, preserve environment/ipsec-apply-result.txt for diagnosis.")
        }
    }
}
try {
    $address=$null
    Require ([Net.IPAddress]::TryParse($Peer,[ref]$address) -and $address.AddressFamily -eq [Net.Sockets.AddressFamily]::InterNetwork) 'Enter an IPv4 address.'
    $bytes=$address.GetAddressBytes()
    Require ($bytes[0] -ne 0 -and $bytes[0] -ne 127 -and $bytes[0] -lt 224 -and $Peer -eq $address.ToString()) 'Peer must be a canonical remote unicast IPv4 address.'
    Require ([IO.Path]::GetFileName($SenderPath) -eq 'ndi_sender.exe' -and (Test-Path -LiteralPath $SenderPath -PathType Leaf)) 'Unexpected sender EXE path.'
    if($Action -eq 'Validate') {
        Require (@(OtherAddresses $Peer).Count -ge 4 -and @(OtherAddresses $Peer).Count -le 5) 'Address filter generation failed.'
        WriteResult 'Validation passed; no system settings changed.'
        exit 0
    }
    $stage='Check administrator privileges'
    $principal=[Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
    Require ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) 'Administrator privileges are required.'
    if($Action -eq 'Remove') {
        $stage='Remove this tool''s rules'
        ClearOurPolicy
        WriteResult 'Removed this tool''s IPsec/firewall rules. Existing rules and firewall profiles retained.'
        exit 0
    }
    if($Action -eq 'Apply') {
        $stage='Check Windows IPsec / firewall services'
        foreach($serviceName in @('BFE','MpsSvc','IKEEXT','PolicyAgent')) {
            $service=Get-Service -Name $serviceName
            Require ($service.StartType -ne 'Disabled') "Windows service $serviceName is disabled. Enable this service before configuring IPsec."
        }
        $stage='Read protected shared key'
        # Read DPAPI-protected bytes from this user's settings; never put PSK in
        # command-line arguments, text files, diagnostics or pipeline output.
        Add-Type -AssemblyName System.Security
        $stored=Get-ItemProperty 'HKCU:\Software\Apotheosis\NdiSender'
        Require ($stored.Key -match '^[0-9a-fA-F]+$' -and $stored.Key.Length%2 -eq 0) 'Protected key missing.'
        $protected=New-Object byte[] ($stored.Key.Length/2)
        for($i=0;$i -lt $protected.Length;$i++) { $protected[$i]=[Convert]::ToByte($stored.Key.Substring($i*2,2),16) }
        $plain=[Security.Cryptography.ProtectedData]::Unprotect($protected,$null,[Security.Cryptography.DataProtectionScope]::CurrentUser)
        Require ($plain.Length -eq 32) 'Invalid shared key.'
        $sharedKey=[BitConverter]::ToString($plain).Replace('-','').ToLowerInvariant()
        [Array]::Clear($plain,0,$plain.Length)
        $stage='Remove previous Apotheosis rules'
        ClearOurPolicy
        try {
            $stage='Create shared-key authentication proposal'
            $authProposal=New-NetIPsecAuthProposal -Machine -PreSharedKey $sharedKey
            $stage='Create shared-key authentication set'
            $null=New-NetIPsecPhase1AuthSet -PolicyStore PersistentStore -Name $authName -DisplayName 'Apotheosis NDI shared key' -Proposal $authProposal
            $stage='Create AES256/SHA256 encryption proposal'
            $cryptoProposal=New-NetIPsecQuickModeCryptoProposal -Encapsulation ESP -Encryption AES256 -ESPHash SHA256 -MaxMinutes 30 -MaxKiloBytes 1000000
            $stage='Create encryption set'
            $null=New-NetIPsecQuickModeCryptoSet -PolicyStore PersistentStore -Name $cryptoName -DisplayName 'Apotheosis NDI AES256' -Proposal $cryptoProposal
            $stage='Create mandatory IPsec rule'
            $null=New-NetIPsecRule -PolicyStore PersistentStore -Name $policyName -DisplayName 'Apotheosis encrypted NDI peer' -Mode Transport -RemoteAddress $Peer -InboundSecurity Require -OutboundSecurity Require -Phase1AuthSet $authName -QuickModeCryptoSet $cryptoName -KeyModule IKEv1 -Profile Any
            $stage='Create encrypted inbound firewall rule'
            $null=New-NetFirewallRule -PolicyStore PersistentStore -Name "${prefix}Peer-Inbound" -DisplayName 'Apotheosis encrypted peer inbound' -Direction Inbound -Action Allow -RemoteAddress $Peer -Authentication Required -Encryption Required -Profile Any
            $stage='Allow IKE negotiation'
            $null=New-NetFirewallRule -PolicyStore PersistentStore -Name "${prefix}IKE" -DisplayName 'Apotheosis IKE negotiation' -Direction Inbound -Action Allow -Protocol UDP -LocalPort 500,4500 -RemoteAddress $Peer -Profile Any
            $stage='Allow encrypted ESP traffic'
            $null=New-NetFirewallRule -PolicyStore PersistentStore -Name "${prefix}ESP" -DisplayName 'Apotheosis IPsec ESP' -Direction Inbound -Action Allow -Protocol 50 -RemoteAddress $Peer -Profile Any
            InstallSenderRestrictions
            $stage='Enable Windows firewall profiles'
            Set-NetFirewallProfile -Profile Domain,Private,Public -Enabled True
            $stage='Save applied configuration'
            Set-ItemProperty 'HKCU:\Software\Apotheosis\NdiSender' -Name AppliedPeer -Value $Peer
            Set-ItemProperty 'HKCU:\Software\Apotheosis\NdiSender' -Name AppliedRole -Value $Role
            Set-ItemProperty 'HKCU:\Software\Apotheosis\NdiSender' -Name AppliedKey -Value $stored.Key
            $stage='Verify active encryption policy'
            VerifyPolicy
        } catch {
            # Cleanup must not replace the original provider failure.
            $applyFailure=$_
            try { ClearOurPolicy } catch { }
            throw $applyFailure
        } finally { $authProposal=$null }
        WriteResult "NDI IPsec policy configured. Role: $Role; peer: $Peer. AES256/SHA256, mandatory both directions. Configure the other computer before sending."
    } elseif($Action -eq 'Status') {
        $stage='Verify active policy and encrypted connection'
        VerifyPolicy
        $associations=@(Get-NetIPsecQuickModeSA | Where-Object { $_.RemoteEndpoint -eq $Peer })
        Require ($associations.Count -gt 0) 'Policy exists, but no live encrypted peer association yet.'
        WriteResult ("Live IPsec peer association found. This verifies IPsec, not NDI source discovery or video reception.`r`n"+($associations | Select-Object LocalEndpoint,RemoteEndpoint,Direction,EncapsulationMode,FirstTransformType,FirstCipherAlgorithm,FirstIntegrityAlgorithm,SecondTransformType,SecondCipherAlgorithm,SecondIntegrityAlgorithm | Out-String))
    } else {
        $stage='Verify active encryption policy'
        VerifyPolicy
        WriteResult 'Mandatory encrypted NDI policy verified. Live encryption still requires the matching peer policy.'
    }
    exit 0
} catch {
    $failure=$_
    $detail=SafeDetail $failure.Exception.Message
    $errorId=SafeDetail $failure.FullyQualifiedErrorId
    $hresult='0x{0:X8}' -f ($failure.Exception.HResult -band 0xffffffffL)
    $native=$failure.Exception.NativeErrorCode
    WriteResult "NDI IPsec $Action failed`r`nStep: $stage`r`nRole: $Role; peer: $Peer`r`n$detail`r`nError: $errorId`r`nHRESULT: $hresult; CIM: $native"
    exit 1
} finally { $sharedKey=$null; $stored=$null }
