# Sourced by the native build scripts.
case "$1" in
    kindlepw2) KL_ARM_TRIPLE=arm-linux-musleabi ;;
    kindlehf) KL_ARM_TRIPLE=arm-linux-musleabihf ;;
    *) echo 'unknown Kindle ARM target' >&2; exit 2 ;;
esac
