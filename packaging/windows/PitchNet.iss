; PitchNet Windows installer.

#define MyAppName "PitchNet"
#define MyAppVersion "1.1.0"
#define MyAppPublisher "Session Loops"
#define MyAppURL "https://www.sessionloops.com/"
#define MyAppExeName "PitchNet.exe"

[Setup]
; This script lives in packaging\windows. SourceDir points back at the repository
; root so every relative path below (build\..., Resources\..., Output\...) is
; resolved from the repo root, exactly as when the script sat there.
SourceDir=..\..
OutputDir=Output
AppId={{D6C85D0D-3B96-4B45-B8B5-3E25B18D24F0}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}
AppUpdatesURL={#MyAppURL}
DefaultDirName={code:getPreProgramPath}\{#MyAppName}
DefaultGroupName={#MyAppPublisher}
DisableProgramGroupPage=yes
OutputBaseFilename=PitchNet_Installer
ArchitecturesInstallIn64BitMode=x64compatible
SetupIconFile=build\PitchNet_artefacts\JuceLibraryCode\icon.ico
Compression=lzma
SolidCompression=yes
WizardStyle=modern
InfoBeforeFile=THIRD_PARTY_NOTICES.txt
; Code signing. Setup must be signed by the compiler itself, not added to
; the finished .exe afterwards: Setup unpacks and runs an inner <name>.tmp program
; and an uninstaller, and only compile-time signing covers those. Signing just the
; outer .exe leaves the .tmp unsigned, and Smart App Control blocks it (Error 4551,
; CodeIntegrity Event 3077).
; Define the "pitchnet" sign tool when compiling, for example:
;   ISCC /S"pitchnet=signtool.exe sign /fd sha256 /tr http://timestamp.digicert.com /td sha256 /sha1 <thumbprint> $f" packaging\windows\PitchNet.iss
; (or Tools > Configure Sign Tools in the IDE). Compiling without it fails on purpose.
SignTool=pitchnet
SignedUninstaller=yes

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Types]
Name: "custom"; Description: "Custom installation"; Flags: iscustom

[Components]
Name: "main"; Description: "Standalone application and runtime resources"; Types: custom; Flags: fixed
Name: "vst3"; Description: "VST3"; Types: custom
Name: "aax"; Description: "AAX"; Types: custom

[Files]
Source: "build\PitchNet_artefacts\Release\PitchNet.exe"; DestDir: "{app}"; Components: main; Flags: ignoreversion signonce
Source: "build\PitchNet_artefacts\Release\onnxruntime.dll"; DestDir: "{app}"; Components: main; Flags: ignoreversion
Source: "build\PitchNetPlugin_artefacts\Release\VST3\PitchNet.vst3\*"; Excludes: "\Contents\x86_64-win\PitchNet.vst3"; DestDir: "{code:getVST64Dir}"; Components: vst3; Flags: ignoreversion recursesubdirs createallsubdirs
; The plugin binary is listed separately so it can be signed (the bundle also holds non-PE files signtool cannot sign).
Source: "build\PitchNetPlugin_artefacts\Release\VST3\PitchNet.vst3\Contents\x86_64-win\PitchNet.vst3"; DestDir: "{code:getVST64Dir}\Contents\x86_64-win"; Components: vst3; Flags: ignoreversion signonce
; AAX is signed by PACE wraptool before packaging; do not re-sign it here.
Source: "build\PitchNetPlugin_artefacts\Release\AAX\PitchNet.aaxplugin\*"; DestDir: "{code:getPreAAXPath}"; Components: aax; Flags: ignoreversion recursesubdirs createallsubdirs
; The models a release build loads, listed by name so nothing else in
; Resources\models is packaged; a missing file stops the compile. Not shipped:
; SwiftF0, FCPE and its tables and RMVPE (debug-only detectors; release builds use
; AstraF0) and pc_nsf_hifigan.mlmodelc (the macOS CoreML vocoder).
Source: "Resources\models\astra_f0.onnx"; DestDir: "{commonappdata}\{#MyAppPublisher}\{#MyAppName}\models"; Components: main; Flags: ignoreversion
Source: "Resources\models\pc_nsf_hifigan.onnx"; DestDir: "{commonappdata}\{#MyAppPublisher}\{#MyAppName}\models"; Components: main; Flags: ignoreversion
Source: "Resources\models\basic_pitch_nmp.onnx"; DestDir: "{commonappdata}\{#MyAppPublisher}\{#MyAppName}\models"; Components: main; Flags: ignoreversion
Source: "Resources\models\yamnet.onnx"; DestDir: "{commonappdata}\{#MyAppPublisher}\{#MyAppName}\models"; Components: main; Flags: ignoreversion
Source: "Resources\models\GAME\encoder.onnx"; DestDir: "{commonappdata}\{#MyAppPublisher}\{#MyAppName}\models\GAME"; Components: main; Flags: ignoreversion
Source: "Resources\models\GAME\segmenter.onnx"; DestDir: "{commonappdata}\{#MyAppPublisher}\{#MyAppName}\models\GAME"; Components: main; Flags: ignoreversion
Source: "Resources\models\GAME\estimator.onnx"; DestDir: "{commonappdata}\{#MyAppPublisher}\{#MyAppName}\models\GAME"; Components: main; Flags: ignoreversion
Source: "Resources\models\GAME\bd2dur.onnx"; DestDir: "{commonappdata}\{#MyAppPublisher}\{#MyAppName}\models\GAME"; Components: main; Flags: ignoreversion
Source: "Resources\models\GAME\dur2bd.onnx"; DestDir: "{commonappdata}\{#MyAppPublisher}\{#MyAppName}\models\GAME"; Components: main; Flags: ignoreversion
Source: "Resources\models\GAME\config.json"; DestDir: "{commonappdata}\{#MyAppPublisher}\{#MyAppName}\models\GAME"; Components: main; Flags: ignoreversion
Source: "Resources\fonts\Montserrat-Medium.ttf"; DestDir: "{commonfonts}"; FontInstall: "Montserrat-Medium"; Components: main; Flags: onlyifdoesntexist uninsneveruninstall
Source: "Resources\fonts\Montserrat-Regular.ttf"; DestDir: "{commonfonts}"; FontInstall: "Montserrat-Regular"; Components: main; Flags: onlyifdoesntexist uninsneveruninstall
; Microsoft Visual C++ Redistributable (x64). PitchNet links its own C++ runtime
; statically, but onnxruntime.dll still needs the shared one. Not in git: download
; https://aka.ms/vs/17/release/vc_redist.x64.exe to packaging\windows before
; compiling; a missing file stops the compile.
Source: "packaging\windows\vc_redist.x64.exe"; DestDir: "{tmp}"; Components: main; Flags: ignoreversion deleteafterinstall; Check: needsVCRedist
; NOTE: Don't use "Flags: ignoreversion" on any shared system files.

[InstallDelete]
; Models shipped by versions before the switch to AstraF0.
Type: files; Name: "{commonappdata}\{#MyAppPublisher}\{#MyAppName}\models\swift_f0.onnx"
Type: files; Name: "{commonappdata}\{#MyAppPublisher}\{#MyAppName}\models\fcpe.onnx"
Type: files; Name: "{commonappdata}\{#MyAppPublisher}\{#MyAppName}\models\mel_filterbank.bin"
Type: files; Name: "{commonappdata}\{#MyAppPublisher}\{#MyAppName}\models\cent_table.bin"

[Run]
Filename: "{tmp}\vc_redist.x64.exe"; Parameters: "/install /quiet /norestart"; StatusMsg: "Installing the Microsoft Visual C++ runtime..."; Components: main; Flags: waituntilterminated; Check: needsVCRedist

[Icons]
Name: "{group}\{cm:UninstallProgram,{#MyAppName}}"; Filename: "{uninstallexe}"
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; WorkingDir: "{app}"

[Code]
var
  Page64: TInputDirWizardPage;

function getPreProgramPath(Param: String): String;
begin
  Result := 'C:\Program Files\{#MyAppPublisher}';
end;

function getPreVST64Path(Param: String): String;
begin
  Result := 'C:\Program Files\Common Files\VST3\{#MyAppPublisher}\{#MyAppName}.vst3';
end;

function getPreAAXPath(Param: String): String;
begin
  Result := 'C:\Program Files\Common Files\Avid\Audio\Plug-Ins\{#MyAppName}.aaxplugin';
end;

// The plugin bundle's folder: the one chosen on the VST3 page, which may be the
// bundle itself (the default) or the folder that should hold it.
function getVST64Dir(Param: String): String;
begin
  Result := getPreVST64Path('');
  if (Page64 <> nil) and (Trim(Page64.Values[0]) <> '') then
    Result := RemoveBackslashUnlessRoot(Trim(Page64.Values[0]));
  if CompareText(ExtractFileExt(Result), '.vst3') <> 0 then
    Result := AddBackslash(Result) + '{#MyAppName}.vst3';
end;

// Remembers the choice, so an update replaces the plugin where it is.
procedure RegisterPreviousData(PreviousDataKey: Integer);
begin
  SetPreviousData(PreviousDataKey, 'VST3Dir', getVST64Dir(''));
end;

// True when the installed x64 runtime is missing or older than 14.40, the first
// whose msvcp140.dll supports code built with VS 2022 17.10 or later.
function needsVCRedist: Boolean;
var
  Major, Minor: Cardinal;
begin
  Result := True;
  if RegQueryDWordValue(HKLM64, 'SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64', 'Major', Major) and
     RegQueryDWordValue(HKLM64, 'SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64', 'Minor', Minor) then
    Result := (Major < 14) or ((Major = 14) and (Minor < 40));
end;

// Skip the VST3 folder page when VST3 is not being installed.
function ShouldSkipPage(PageID: Integer): Boolean;
begin
  Result := (Page64 <> nil) and (PageID = Page64.ID) and
            not WizardIsComponentSelected('vst3');
end;

procedure InitializeWizard;
begin
  if IsWin64 then
  begin
    Page64 := CreateInputDirPage(wpSelectComponents,
      'Select VST3 Plugins Directory',
      'Where should the VST3 plugin be installed?',
      'Most DAWs find the default folder by themselves, so click Next unless you keep VST3 plugins somewhere else.',
      False, '');

    Page64.Add('');
    Page64.Values[0] := GetPreviousData('VST3Dir', getPreVST64Path(''));
  end;
end;
