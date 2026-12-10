# Embedded by CMake. Run inside the private staging directory, after signing.
set -eu
export LC_ALL=C
umask 022
format=$1 slug=$2 version=$3 arch=$4 app_id=$5
export SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-0}
case "$arch" in
  x64) debarch=amd64; rpmarch=x86_64; machine='Advanced Micro Devices X86-64';;
  arm64) debarch=arm64; rpmarch=aarch64; machine=AArch64;;
  *) exit 2;;
esac

case "$format" in
deb|rpm)
  mkdir -p .root/usr/lib .root/usr/bin
  mv "$slug" ".root/usr/lib/$slug"
  ln -s "../lib/$slug/$slug" ".root/usr/bin/$slug"
  if [ "$format" = deb ]; then
    mkdir .root/DEBIAN
    cat >.root/DEBIAN/control <<CONTROL
Package: $slug
Version: $version
Architecture: $debarch
Maintainer: Tureen packager <noreply@tureen.invalid>
Description: $slug desktop application
Depends: libwebkit2gtk-4.1-0, libssl3, zlib1g
Section: utils
Priority: optional
CONTROL
    find .root -exec touch -h -d "@$SOURCE_DATE_EPOCH" {} +
    dpkg-deb --root-owner-group --build .root package.out
  else
    # Keep project path characters out of RPM macro expansion.
    rpmroot=$(mktemp -d /tmp/tureen-rpm.XXXXXXXX)
    trap 'rm -rf -- "$rpmroot"' EXIT
    mv .root "$rpmroot/payload"
    mkdir "$rpmroot/db"
    cd "$rpmroot"
    cat >app.spec <<SPEC
Name: $slug
Version: $(printf '%s' "$version" | tr - '~')
Release: 1
Summary: $slug desktop application
License: Unspecified
Requires: webkit2gtk4.1
%description
Packaged $slug desktop application.
%install
mkdir -p "%{buildroot}"
cp -a %{_topdir}/payload/. "%{buildroot}/"
%files
/usr/bin/$slug
/usr/lib/$slug
SPEC
    # Do not strip or rewrite a verified or signed executable.
    rpmbuild -bb --target "$rpmarch" --define "_topdir $rpmroot" --define "_dbpath $rpmroot/db" \
      --define '__os_install_post %{nil}' --define '_build_id_links none' \
      --define 'use_source_date_epoch_as_buildtime 1' --define '_buildhost reproducible' \
      --define 'build_mtime_policy clamp_to_source_date_epoch' app.spec
    cp RPMS/"$rpmarch"/*.rpm "$OLDPWD/package.out"
  fi;;
appimage)
  runtime=${TUREEN_APPIMAGE_RUNTIME:?set TUREEN_APPIMAGE_RUNTIME to a trusted target type-2 runtime}
  notices=${TUREEN_APPIMAGE_NOTICES:?set TUREEN_APPIMAGE_NOTICES to the runtime license notices}
  test "$(od -An -tx1 -j8 -N3 "$runtime" | tr -d ' \n')" = 414902
  readelf -h "$runtime" | grep -F "Machine:" | grep -F "$machine" >/dev/null
  mkdir -p AppDir/usr/lib
  install -m644 "$notices" AppDir/AppImage-LICENSE.txt
  mv "$slug" AppDir/usr/lib/
  ln -s "usr/lib/$slug/$slug" AppDir/AppRun
  cat >"AppDir/$slug.desktop" <<DESKTOP
[Desktop Entry]
Type=Application
Name=$slug
Exec=$slug
Icon=$slug
Categories=Utility;
DESKTOP
  printf '%s\n' '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64"><circle cx="32" cy="32" r="28" fill="#386c82"/></svg>' >"AppDir/$slug.svg"
  ln -s "$slug.svg" AppDir/.DirIcon
  # squashfs-tools rejects mixing SOURCE_DATE_EPOCH with explicit timestamps.
  env -u SOURCE_DATE_EPOCH mksquashfs AppDir image.sqfs -noappend -all-root -comp gzip \
    -all-time "$SOURCE_DATE_EPOCH" -mkfs-time "$SOURCE_DATE_EPOCH" -processors 1
  cat "$runtime" image.sqfs >package.out;;
nsis)
  cat >app.nsi <<NSI
Unicode true
Name "$slug"
OutFile "package.out"
RequestExecutionLevel user
InstallDir "\$LOCALAPPDATA\\Programs\\$slug"
Section
SetOutPath "\$INSTDIR"
File /r "$slug\\*"
CreateShortcut "\$SMPROGRAMS\\$slug.lnk" "\$INSTDIR\\$slug.exe"
SectionEnd
NSI
  makensis -V2 app.nsi;;
msi)
  python3 - "$slug" "$version" "$app_id" <<'WIX'
from pathlib import Path
import re
import sys
import uuid
import xml.etree.ElementTree as ET

slug, version, app_id = sys.argv[1:]
if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version) or any(
        int(n) > limit for n, limit in zip(version.split("."), (255, 255, 65535))):
    sys.exit("MSI requires a three-part numeric version (up to 255.255.65535)")

def guid(key):
    return str(uuid.uuid5(uuid.NAMESPACE_DNS, app_id + ":x64:" + key)).upper()

add = ET.SubElement
wix = ET.Element("Wix", xmlns="http://schemas.microsoft.com/wix/2006/wi")
product = add(wix, "Product", Name=slug, Id=guid("product:" + version), UpgradeCode=guid("upgrade"),
              Language="1033", Version=version, Manufacturer=app_id)
add(product, "Package", InstallerVersion="200", Compressed="yes", InstallScope="perMachine")
add(product, "MajorUpgrade", DowngradeErrorMessage="A newer version is already installed.")
add(product, "Media", Id="1", Cabinet="app.cab", EmbedCab="yes")
root = add(product, "Directory", Id="TARGETDIR", Name="SourceDir")
programs = add(root, "Directory", Id="ProgramFiles64Folder")
directories = {Path(slug): add(programs, "Directory", Id="INSTALLDIR", Name=slug)}
feature = add(product, "Feature", Id="Application", Title=slug, Level="1")
for path in sorted(Path(slug).rglob("*")):
    if not re.fullmatch(r"[A-Za-z0-9_. -]+", path.name):
        sys.exit("Unsupported MSI file name: " + str(path))
    parent = directories[path.parent]
    key = guid(str(path)).replace("-", "")
    if path.is_dir():
        directories[path] = add(parent, "Directory", Id="d" + key, Name=path.name)
    else:
        component = add(parent, "Component", Id="c" + key, Guid=guid("component:" + str(path)), Win64="yes")
        add(component, "File", Id="f" + key, Source=str(path), KeyPath="yes")
        add(feature, "ComponentRef", Id="c" + key)
ET.ElementTree(wix).write("app.wxs", encoding="utf-8", xml_declaration=True)
WIX
  wixl -a x64 -o package.out app.wxs;;
*) exit 2;;
esac
