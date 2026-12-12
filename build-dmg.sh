APP="build/FPV Display.app"
STAGE="dmg-stage"
DMG="dist/FPVDisplay1.0.0.dmg"

rm -rf "$STAGE" && mkdir -p "$STAGE"
cp -R "$APP" "$STAGE/"
ln -s /Applications "$STAGE/Applications"   # ドラッグインストール用

mkdir -p dist
hdiutil create \
  -volname "FPVDisplay" \
  -srcfolder "$STAGE" \
  -ov \
  -format UDZO \
  -imagekey zlib-level=9 \
  "$DMG"

rm -rf "$STAGE"
