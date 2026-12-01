#!/usr/bin/env python3
"""Generate eduke32-uwp.vcxproj (Xbox Series / UWP build) from the desktop projects.

The desktop projects in platform/Windows stay the source of truth for the file
lists: this script reads them, drops files that only make sense on Win32
desktop, and writes a single UWP application project that compiles everything.

Run it again whenever files are added to or removed from the desktop projects:

    python platform/UWP/gen_uwp_project.py
"""

import os
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
WINDOWS = os.path.join(HERE, "..", "Windows")
NS = "{http://schemas.microsoft.com/developer/msbuild/2003}"

# (desktop project, object subdir, extra per-file defines, files to drop on UWP)
PROJECTS = [
    ("build.vcxproj", "build", "", {
        "winlayer.cpp", "rawinput.cpp", "sdlayer12.cpp", "sdlkeytrans.cpp",
        "dynamicgtk.cpp", "gtkbits.cpp", "wiibits.cpp",
        "winbits.cpp",  # replaced by uwpbits.cpp
    }),
    ("audiolib.vcxproj", "audiolib", "", {
        "driver_alsa.cpp", "driver_directsound.cpp", "driver_winmm.cpp",
        "music_external.cpp",
    }),
    ("mact.vcxproj", "mact", "", set()),
    ("glad.vcxproj", "glad", "", {"glad_wgl.c"}),
    ("imgui.vcxproj", "imgui", "", {"imgui_impl_win32.cpp"}),
    ("libxmp-lite.vcxproj", "libxmp", "HAVE_ROUND;LIBXMP_CORE_PLAYER;LIBXMP_NO_PROWIZARD;LIBXMP_NO_DEPACKERS;BUILDING_STATIC", set()),
    ("eduke32.vcxproj", "duke3d", "", {
        "startgtk.game.cpp", "startwin.game.cpp", "mdump.cpp",
        "winbits.cpp",  # desktop-only (update check, Windows shell)
    }),
]

# UWP-only sources that have no desktop counterpart in the projects above.
EXTRA_SOURCES = [
    (r"..\..\source\build\src\uwpbits.cpp", "build", ""),
]

COMMON_DEFINES = ";".join([
    "_CRT_SECURE_NO_WARNINGS", "_CRT_NONSTDC_NO_WARNINGS", "WIN32", "NOASM=1",
    "RENDERTYPESDL=1", "MIXERTYPESDL=1", "SDL_USEFOLDER", "SDL_TARGET=2",
    "USE_OPENGL=1", "POLYMER=1", "HAVE_VORBIS", "HAVE_XMP", "SPLITSCREEN_MOD_HACKS",
    "EDUKE32_UWP=1", "_WIN32_WINNT=0x0A00", "WINVER=0x0A00",
])

INCLUDE_DIRS = ";".join([
    r"$(ProjectDir)include",            # UWP SDL2 headers first (<SDL2/SDL.h>)
    r"$(ProjectDir)include\SDL2",       # ... and bare <SDL.h> (imgui)
    r"..\Windows\include",
    r"..\..\source\build\include",
    r"..\..\source\mact\include",
    r"..\..\source\audiolib\include",
    r"..\..\source\glad\include",
    r"..\..\source\libxmp-lite\include",
    r"..\..\source\libxmp-lite\include\libxmp-lite",
    r"..\..\source\voidwrap\include",
    r"..\..\source\imgui\include",
])

# Runtime DLLs placed at the package root: SDL2 for UWP, Mesa-UWP OpenGL, and the
# DXIL validator from the Windows SDK redist folder (Mesa's D3D12 driver loads it to
# sign the shaders it compiles; unsigned DXIL can be rejected by D3D12).
RUNTIME_DLLS = ["SDL2.dll", "opengl32.dll", "libgallium_wgl.dll", "libglapi.dll", "z-1.dll", "dxil.dll"]

# Game files shipped inside the package (paths relative to the repo root).
GAME_FILES = [
    "duke3d.def", "eduke32.dat", "splitscreen_hud.def", "splitscreen_levelthumbs.def",
    "splitscreen_logo.def", "splitscreen_rpg.def",
]
GAME_DIRS = ["levelthumbs", "assets"]  # copied recursively


def read_project(name):
    root = ET.parse(os.path.join(WINDOWS, name)).getroot()
    compiles, custom = [], []
    for item in root.iter(NS + "ClCompile"):
        inc = item.get("Include")
        if not inc or "$(IntermediateOutputPath)" in inc:
            continue
        excluded = False
        for child in item:
            if child.tag == NS + "ExcludedFromBuild" and (child.text or "").lower() == "true":
                cond = child.get("Condition", "")
                if not cond or ("Release" in cond and "x64" in cond):
                    excluded = True
        compiles.append((inc, excluded))
    for item in root.iter(NS + "CustomBuild"):
        custom.append(item)
    return compiles, custom


def esc(s):
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace('"', "&quot;")


def main():
    items = []
    custom_xml = []
    generated = []
    for proj, group, defines, drop in PROJECTS:
        compiles, custom = read_project(proj)
        for inc, excluded in compiles:
            base = inc.replace("\\", "/").split("/")[-1]
            if excluded or base in drop:
                continue
            items.append((inc, group, defines))
        for cb in custom:
            inc = cb.get("Include")
            cmd = outputs = msg = None
            for child in cb:
                tag = child.tag.replace(NS, "")
                if tag == "Command":
                    cmd = child.text
                elif tag == "Outputs":
                    outputs = child.text
                elif tag == "Message":
                    msg = child.text
            custom_xml.append(
                f'    <CustomBuild Include="{esc(inc)}">\n'
                f'      <FileType>Document</FileType>\n'
                + (f'      <Message>{esc(msg)}</Message>\n' if msg else "")
                + f'      <Command>{esc(cmd)}</Command>\n'
                f'      <Outputs>{esc(outputs)}</Outputs>\n'
                f'    </CustomBuild>\n')
            fname = inc.replace("\\", "/").split("/")[-1]
            generated.append((f"$(IntermediateOutputPath){fname}.cpp", group, ""))

    out = []
    w = out.append
    w('<?xml version="1.0" encoding="utf-8"?>\n')
    w('<!-- GENERATED by gen_uwp_project.py from platform/Windows/*.vcxproj. Do not edit by hand. -->\n')
    w('<Project DefaultTargets="Build" ToolsVersion="17.0" xmlns="http://schemas.microsoft.com/developer/msbuild/2003">\n')
    w('  <ItemGroup Label="ProjectConfigurations">\n')
    for cfg in ("Debug", "Release"):
        w(f'    <ProjectConfiguration Include="{cfg}|x64">\n      <Configuration>{cfg}</Configuration>\n      <Platform>x64</Platform>\n    </ProjectConfiguration>\n')
    w('  </ItemGroup>\n')
    w('''  <PropertyGroup Label="Globals">
    <ProjectGuid>{58F14ABA-D00C-4558-BECB-05ED170E8AEF}</ProjectGuid>
    <RootNamespace>EDuke32SplitScreen</RootNamespace>
    <DefaultLanguage>en-US</DefaultLanguage>
    <MinimumVisualStudioVersion>17.0</MinimumVisualStudioVersion>
    <AppContainerApplication>true</AppContainerApplication>
    <ApplicationType>Windows Store</ApplicationType>
    <ApplicationTypeRevision>10.0</ApplicationTypeRevision>
    <WindowsTargetPlatformVersion>10.0.22621.0</WindowsTargetPlatformVersion>
    <WindowsTargetPlatformMinVersion>10.0.19041.0</WindowsTargetPlatformMinVersion>
  </PropertyGroup>
  <Import Project="$(VCTargetsPath)\\Microsoft.Cpp.Default.props" />
  <PropertyGroup Label="Configuration">
    <ConfigurationType>Application</ConfigurationType>
    <PlatformToolset>v143</PlatformToolset>
    <CharacterSet>NotSet</CharacterSet>
  </PropertyGroup>
  <PropertyGroup Label="Configuration" Condition="'$(Configuration)'=='Debug'">
    <UseDebugLibraries>true</UseDebugLibraries>
  </PropertyGroup>
  <PropertyGroup Label="Configuration" Condition="'$(Configuration)'=='Release'">
    <UseDebugLibraries>false</UseDebugLibraries>
    <WholeProgramOptimization>true</WholeProgramOptimization>
  </PropertyGroup>
  <Import Project="$(VCTargetsPath)\\Microsoft.Cpp.props" />
  <PropertyGroup>
    <!-- AppContainer props force Unicode; the engine calls the ANSI Win32 APIs. -->
    <CharacterSet>NotSet</CharacterSet>
    <TargetName>eduke32-split-screen</TargetName>
    <OutDir>$(ProjectDir)bin\\$(Platform)\\$(Configuration)\\</OutDir>
    <IntDir>$(ProjectDir)obj\\$(Platform)\\$(Configuration)\\</IntDir>
    <AppxPackageDir>$(ProjectDir)AppPackages\\</AppxPackageDir>
    <AppxBundle>Never</AppxBundle>
    <UapAppxPackageBuildMode>SideloadOnly</UapAppxPackageBuildMode>
    <AppxPackageSigningEnabled>true</AppxPackageSigningEnabled>
    <PackageCertificateKeyFile>$(ProjectDir)eduke32-uwp_TemporaryKey.pfx</PackageCertificateKeyFile>
    <AppxAutoIncrementPackageRevision>false</AppxAutoIncrementPackageRevision>
    <GenerateAppInstallerFile>false</GenerateAppInstallerFile>
    <AppxSymbolPackageEnabled>false</AppxSymbolPackageEnabled>
    <CustomBuildBeforeTargets>BuildGenerateSources</CustomBuildBeforeTargets>
  </PropertyGroup>
''')
    w(f'''  <ItemDefinitionGroup>
    <ClCompile>
      <PreprocessorDefinitions>{COMMON_DEFINES};%(PreprocessorDefinitions)</PreprocessorDefinitions>
      <AdditionalIncludeDirectories>{INCLUDE_DIRS};%(AdditionalIncludeDirectories)</AdditionalIncludeDirectories>
      <DisableSpecificWarnings>4996;4244;4018;4267</DisableSpecificWarnings>
      <AdditionalOptions>/J /bigobj /UUNICODE /U_UNICODE %(AdditionalOptions)</AdditionalOptions>
      <CompileAsWinRT>false</CompileAsWinRT>
      <SDLCheck>false</SDLCheck>
      <PrecompiledHeader>NotUsing</PrecompiledHeader>
      <MultiProcessorCompilation>true</MultiProcessorCompilation>
      <WarningLevel>Level3</WarningLevel>
      <ConformanceMode>true</ConformanceMode>
      <LanguageStandard>stdcpp14</LanguageStandard>
      <ExceptionHandling>SyncCThrow</ExceptionHandling>
      <FunctionLevelLinking>true</FunctionLevelLinking>
    </ClCompile>
    <Link>
      <SubSystem>Windows</SubSystem>
      <AdditionalLibraryDirectories>$(ProjectDir)lib\\$(Platform);%(AdditionalLibraryDirectories)</AdditionalLibraryDirectories>
      <AdditionalDependencies>SDL2.lib;WindowsApp.lib;%(AdditionalDependencies)</AdditionalDependencies>
      <GenerateWindowsMetadata>false</GenerateWindowsMetadata>
    </Link>
  </ItemDefinitionGroup>
  <ItemDefinitionGroup Condition="'$(Configuration)'=='Debug'">
    <ClCompile>
      <Optimization>Disabled</Optimization>
      <PreprocessorDefinitions>_DEBUG;%(PreprocessorDefinitions)</PreprocessorDefinitions>
      <DebugInformationFormat>ProgramDatabase</DebugInformationFormat>
      <BufferSecurityCheck>false</BufferSecurityCheck>
    </ClCompile>
    <Link>
      <GenerateDebugInformation>true</GenerateDebugInformation>
    </Link>
  </ItemDefinitionGroup>
  <ItemDefinitionGroup Condition="'$(Configuration)'=='Release'">
    <ClCompile>
      <Optimization>MaxSpeed</Optimization>
      <IntrinsicFunctions>true</IntrinsicFunctions>
      <FavorSizeOrSpeed>Speed</FavorSizeOrSpeed>
      <OmitFramePointers>true</OmitFramePointers>
      <PreprocessorDefinitions>NDEBUG;%(PreprocessorDefinitions)</PreprocessorDefinitions>
      <DebugInformationFormat>ProgramDatabase</DebugInformationFormat>
    </ClCompile>
    <Link>
      <LinkTimeCodeGeneration>UseLinkTimeCodeGeneration</LinkTimeCodeGeneration>
      <GenerateDebugInformation>true</GenerateDebugInformation>
    </Link>
  </ItemDefinitionGroup>
''')
    w('  <ItemGroup>\n')
    # C++/CX (/ZW) is incompatible with /permissive- and /J.
    w('    <ClCompile Include="uwp_main.cpp">\n      <CompileAsWinRT>true</CompileAsWinRT>\n      <ConformanceMode>false</ConformanceMode>\n'
      '      <AdditionalOptions>/bigobj</AdditionalOptions>\n      <ObjectFileName>$(IntDir)uwp\\</ObjectFileName>\n    </ClCompile>\n')
    for inc, group, defines in items + EXTRA_SOURCES + generated:
        w(f'    <ClCompile Include="{esc(inc)}">\n')
        w(f'      <ObjectFileName>$(IntDir){group}\\</ObjectFileName>\n')
        if defines:
            w(f'      <PreprocessorDefinitions>{defines};%(PreprocessorDefinitions)</PreprocessorDefinitions>\n')
        w('    </ClCompile>\n')
    w('  </ItemGroup>\n')
    w('  <ItemGroup>\n')
    w(''.join(custom_xml))
    w('  </ItemGroup>\n')
    w('  <ItemGroup>\n    <AppxManifest Include="Package.appxmanifest">\n      <SubType>Designer</SubType>\n    </AppxManifest>\n  </ItemGroup>\n')
    w('  <ItemGroup>\n')
    for asset in sorted(os.listdir(os.path.join(HERE, "Assets"))):
        w(f'    <Image Include="Assets\\{asset}" />\n')
    w('  </ItemGroup>\n')
    w('  <ItemGroup>\n')
    for dll in RUNTIME_DLLS:
        w(f'    <None Include="bin\\$(Platform)\\{dll}">\n      <DeploymentContent>true</DeploymentContent>\n      <Link>{dll}</Link>\n    </None>\n')
    repo = os.path.join(HERE, "..", "..")
    for f in GAME_FILES:
        w(f'    <None Include="..\\..\\{f}">\n      <DeploymentContent>true</DeploymentContent>\n      <Link>{f}</Link>\n    </None>\n')
    for d in GAME_DIRS:
        for dirpath, dirnames, filenames in sorted(os.walk(os.path.join(repo, d))):
            dirnames.sort()
            rel_dir = os.path.relpath(dirpath, repo).replace("/", "\\")
            for name in sorted(filenames):
                rel = f"{rel_dir}\\{name}"
                w(f'    <None Include="..\\..\\{rel}">\n      <DeploymentContent>true</DeploymentContent>\n      <Link>{rel}</Link>\n    </None>\n')
    w('  </ItemGroup>\n')
    w('  <Import Project="$(VCTargetsPath)\\Microsoft.Cpp.targets" />\n')
    w('</Project>\n')

    path = os.path.join(HERE, "eduke32-uwp.vcxproj")
    with open(path, "w", encoding="utf-8", newline="\r\n") as f:
        f.write("".join(out))
    print(f"wrote {path}: {len(items) + len(generated) + 1} sources")


if __name__ == "__main__":
    main()
