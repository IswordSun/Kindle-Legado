#!/bin/sh
# Daily portable native sleep through an observed, independently restored route.
set -eu
umask 077
ROOT=${RUNTIME:-/mnt/us/kindle-legado}
FS=${KL_CORE_RELEASE_TEST_FS:-}
. "$ROOT/bin/platform.sh"
TARGET=$(select_platform)
export KL_CORE_FRAMEWORK_TOOL=${KL_CORE_FRAMEWORK_TOOL:-"$ROOT/bin/$TARGET/framework-session"}
# start.sh already identified the device at launch. Avoid probing hardware
# again every second. Setup and restore always perform their own probe.
if [ "${1:-}" = verify ] && [ -n "${KL_CORE_DEVICE_MODEL:-}" ]; then
 MODEL=$KL_CORE_DEVICE_MODEL
else
 MODEL=$("$ROOT/bin/$TARGET/device-info" --model)
fi
# Match the observed implementation, not a firmware version string. Several
# Kindle models ship the same powerd/libpowerutil pair; keep unknown code closed.
case "$MODEL" in
 Touch2011|Paperwhite1|Paperwhite2|Paperwhite3|Paperwhite4|Paperwhite5|Paperwhite6|Paperwhite7|Oasis1|Oasis2|Oasis3|Basic2014|Basic2016|Basic2019|Basic2022|Basic2024|Basic2026|Scribe|Scribe2025|Colorsoft|Colorsoft2|ScribeColorsoft) ;;
 *) echo 'native sleep contract unavailable for this model' >&2; exit 1;;
esac
# Startup and prepare verify the firmware before the route can be installed.
# The watchdog's verify command checks the live mounts and publisher every second.
if [ "${1:-}" != verify ]; then
POWER=$(sha256sum "$FS/usr/bin/powerd" | awk '{print $1}')
LIB_PATH=/usr/lib/libpowerutil.so.1.0
[ "$MODEL" != Paperwhite1 ] || LIB_PATH=/usr/lib/libpowerutil.so
if [ "$MODEL" = Touch2011 ]; then
 # This stock powerd has no libpowerutil dependency.
 LIB_PATH=builtin
 LIB=builtin
else
 LIB=$(sha256sum "$FS$LIB_PATH" | awk '{print $1}')
fi
reject_firmware() {
 printf 'native_sleep_rejected=firmware target=%s powerd_sha256=%s powerutil_sha256=%s powerutil_path=%s\n' "$TARGET" "$POWER" "$LIB" "$LIB_PATH" >&2
 echo 'native sleep contract unavailable for this firmware/ABI' >&2; exit 1
}
case "$TARGET:$POWER:$LIB" in
 kindlepw2:baf63fa8facdd4342cb6e35ca08c8db6cc34e86c216fb14c7a0354da9ff12698:builtin)
  [ "$MODEL" = Touch2011 ] || reject_firmware;;
 kindlehf:b8ac6b3b8fca49e9c35375a1d02b15e25aed99bb442e4d28f349b08f8eca26a3:8f3781e2974860fc160a6578b776e8d532219bfdaee081482052aa3be17d08c8)
  [ "$MODEL" = Paperwhite6 ] || reject_firmware;;
 kindlehf:5a835af841917543880b2f6831f9997c70ffc1971df506bd79995570579dee3d:8f3781e2974860fc160a6578b776e8d532219bfdaee081482052aa3be17d08c8)
  # Paperwhite 7 and Colorsoft 2 ship this same pair in 5.20.3.
  case "$MODEL" in Paperwhite7|Colorsoft2) ;; *) reject_firmware;; esac;;
 kindlehf:84fb6caedac77db1dc061bf8f19b6b1f87e9413a94fc8a513411bda14799c8ca:b6ee2bbea8a0635648894af99e72efcd47657e786d06cc68af04a74e70c3bcc4)
  case "$MODEL" in Scribe2025|Basic2026) ;; *) reject_firmware;; esac;;
 kindlehf:452502bfeecfbcb73a7c859ad35df9b39858e6f4b03c088d333aa49da808d987:8f3781e2974860fc160a6578b776e8d532219bfdaee081482052aa3be17d08c8)
  case "$MODEL" in Scribe2025|ScribeColorsoft|Basic2026) ;; *) reject_firmware;; esac;;
 kindlepw2:0c161b78f95650e5a1b40e95f2cee5fea75e3f89cd4804453a0bf5b885c0f6ae:45d4e481b6cbe0dc2285432ec8f791fb91785fc2c6e9cfde4451000b4f0f301f)
  [ "$MODEL" = Paperwhite1 ] || reject_firmware;;
 kindlehf:2629b65e4ea4ffb34a8743c0c6aae650b2d24bfe8e06a0ace1a1195120012c69:fe4390fb79b3aa4f3c263acda173c0ba860b4f476c11ae3347e9cc8eae4b19b7|\
 kindlehf:0a7bc4950d50af028aace3ae4a1879496d0ab01d082d59b7559f94a80223283f:964d1d084d2143e157fe7bdc8b73e3818afbbd968b1e80d30b6ede2c329b2f3f|\
 kindlehf:5c175a0c6ec174d2a51012917b14a729724ae205972c7b17f096a865fd49b86b:2d3cc64e5f2a2be0f88f7a323671f2d01918e40f541751a0e1ac4cd3fcd8373d|\
 kindlehf:61430dbd280b56aee5747a00d335a639a139a6bab076200422d894c795ea3210:88419f0ea46ec48718d5991ae0a27fb5d57109110eb0b75dbcf217715bd5121c|\
 kindlehf:9a904d99c5889551753fe1272cf6bde9ccaf38ca6b5c4930fb38052e05a0ecc4:88419f0ea46ec48718d5991ae0a27fb5d57109110eb0b75dbcf217715bd5121c|\
 kindlehf:ab0cee53d41bc2d2dab360166e61f5d97d31db9bd2e2f78c6830fd0aff4879dd:c928b3a005d04eea807ed8537992a930739620bd37b4c390b0e7d697175ace70|\
 kindlehf:eeacf6fd336e7813f1c0d09f7660ebe3c5311b2403b503cd1010d99c8c1ae80d:964d1d084d2143e157fe7bdc8b73e3818afbbd968b1e80d30b6ede2c329b2f3f|\
 kindlepw2:22805090dcde4277a8e38a761c79c29e837eb86a81072cdfe73baadb0f67dbfc:aa07dc449de06cff5fa915f5ea6f93138f694bcb8739f4fd77dfcefba165e97f|\
 kindlepw2:36a4b6f507bfe2783e019bb5329d39d0b717411e958440c538d075497a87b954:a83abf2c1a429720e2f91802a9304fdd530386853a206d067821e1f16650d738|\
 kindlepw2:62969a9d2155ce017b599f4887e270c878f26d10c3429b22967daa0e8af72ecf:2cf9ec18c5ef2e0dd0077c9aec8dc1f36d97cb703b760f62a8b8faf49807bf40|\
 kindlepw2:6fc8f83e899a466b012f5ef48d2a140824645457e6946c3dfca8d88874854ad1:6892fae532a99d8506628bb7484658db2405fcf865697b3f8dfcc64dce202f4e|\
 kindlepw2:7a2b48a25c1ae7ebb3edc10f49add3d6321b81703d1d0e68b0b27cd459ad2d55:db3b8a0bf0b083ebebad110136338b1f32dbd6cc40148e623a917911058c7092|\
 kindlepw2:4892e0a4dd5d3023cc4d5d658272748307cc6699013dcf20ba02db0ddf1e1310:6436cf1ae4687370571141dbaa83621e8c192c176cad6c4da51d10d25b1eb2c7|\
 kindlepw2:926fbfca08a736b3c6a8e622dc1ff160cdacda1544a32e17fc823255e0221dcf:1be8defbffbe30f0612322bab3aba41cd0a2916e850393c5d0a3cf715f5455c4|\
 kindlehf:88fd48d6049808aea09e34e1a4d7acb24919d8e29b70d5e43b379dd32609b8f1:d81510ec85477b033c1b1f169ebf512f6989d886c10b4e9eac56d833e7fa80b4|\
 kindlehf:6457d20da61242305665b0443ca0e1ea80971ed1b9908413be8e30d124e68e8e:fb1ab8b380eb05f707ed979f4748692c3dc20989f29180cc729ba699e9721fe5|\
 kindlehf:e0a0a15b6e5af18f2e8348bd2e63bc8353b2568766c2bc7bdca312cea0d861a9:a40ba0f47487e02b042ede58734d8d9b64f9ef5f15fa49ff0bb76f47344ff63e|\
 kindlehf:a944e489cb56c80e38f74996d06de730384ef8b3064499d088319b657dc21ca8:bdf8c4466952d880ae4590889eb06aa32c59013f2b34fb2232afb7128c0f4a3f|\
 kindlehf:7ad959ea5f41ec072d99ae0f9a782ac9c544e5191e08866fbec759fa02b33a7c:3f10203f4ecbbf3d5d98bd7717d6ad7e104665f40fd9729575a817fe2af19c70|\
 kindlehf:10f5dedfafce4d0eab573d31b37530bb3ef099ac01e8a4757e5d36125643f66d:1781d11b4f653d440b0361d97bdaf10fae5e2f9d555867276a4ecae2c4ef9bf9|\
 kindlepw2:931e5c3332f51143e55ee9e06dfd727565448f530e59fe82684246d4bf3832c0:a60af093e8b976ab6cfe6452dc14492ecfd1f92f66e1d6607ec22a61e985bed8|\
 kindlepw2:b39e2e0ab68e5ee67e6c0e4d0e5b1b17e829c56bf7177ab070fad924664111fe:990f27f4bf290561b8da44ee12750ab95c4d12d0579450a2b641b46b96aa6507|\
 kindlepw2:508984fabe183d0053e514101f7fc1f1393c7400ff52dd749591f04c074cbd47:99efa3e03ecc4a232b1d56d34461792bb514fce6afc7950d49a5ba5bca8c2811|\
 kindlepw2:d8e07f3d8f97fe34e9a4850d0257f271b345bad35842a40a03933f235468651b:d3b3c5e105f403c74a7d752b278897264b50970b2c6af02e89fd4b983934118f|\
 kindlepw2:30c5f0ab0cf4aa0a81fbb305b1ddd4a3c31b679a5d8154556c1d1583dce2e92f:fca244451e7289fa6ba0a7e16b1ed0bef20f17dbb76b82980143273b6b1c48fa|\
 kindlepw2:1df206dad72f6cb57527c5f6018f2d4baeee5cbb61f908618e08445cded855a4:f633a836797a0054decf3f92b8512cb2ca00f5ce65bd93d5c64bfa8858b629ae|\
 kindlepw2:5aecfadb8eb42f49e6229f252a43ddf3167809976f805baee9f95061f11e3eae:49164f55cda727929a5423b4d8d9fa67cbaea254f7026d9102f46bf822d11fb6|\
 kindlepw2:258b1b722264dc931f502c43926991bbd74ab4630b0a1e8b87f7f8b455ad0175:7fdde143ea415acd7215aec318003cefd2dca6584fceb257a0d02e114ad17e01|\
 kindlehf:fc03f6638a74a83229bc98da360893e011ffb28eb070c4061a72abe05b194823:ed25682deec5eb96e354aba146cdcce70d46e6a64a874d91fe90bda8d19da5d6|\
 kindlehf:4915eb0393fb9b16601fbe7432baa06d5541b7ac1c1302bbf33e6f46cd8796dd:c684c5cc27401f7b8493c1369d86d3355740c38e4b840ee9f7d7c9b5857f29ee|\
 kindlehf:f8e38adafda6acac688beb348af8204f8a2b74c17269da83ac5fc6a39689346a:09751cfe516b197d939c54e39eaea36a313275258f467bb8a0ad192f101f7ec8|\
 kindlehf:9868089cd32f72d18a1f465ab2370e6ccc9d228d90be73b77a5c7f20122200dc:1f1cb2606e3284ad8081816820aeecb715cf271e7a20c4f1c2148b4ccf6c1778|\
 kindlehf:31b46320761c236a3bf09003eeaad8377d3eae018a8e24c57dceb56408bc874b:1f1cb2606e3284ad8081816820aeecb715cf271e7a20c4f1c2148b4ccf6c1778|\
 kindlehf:4b674c8bc7666a399df12be5ccc711ba38927d3ae59feb34fc2885016b941720:2daffb15cd292642f3885e8f34c5c30d01936ce4499782976903492962018280|\
 kindlehf:dc8a1aed7300b0a200ed219ba239820123947c3b041d54482200bb39edc4940e:2daffb15cd292642f3885e8f34c5c30d01936ce4499782976903492962018280|\
 kindlehf:65db4733d1cfb7764b649373a93be322ab4c56f8c0f3e64a93aa47f6a69213d6:b6ee2bbea8a0635648894af99e72efcd47657e786d06cc68af04a74e70c3bcc4|\
 kindlehf:e5086ac274c5d1e6e6ca2d592a2fd1fb95436f0353bf50fe972145b65b255004:a461877c6d16859362234d463f85a5169aa1b93834b44f6b04944b907c33fef9|\
 kindlepw2:1b2a4d12900ccb1e58bf4b250e5655f425842b97ec2a4e4a0a596724265d3c09:f141524d5583a4015303681b8a0a632628db5ac8a37fa6519208283e272d5038|\
 kindlehf:7fcc1f5c0df68812ec24e3efad654d17d7f24feabbd7a7b273c3184a16ddb5c8:fe4390fb79b3aa4f3c263acda173c0ba860b4f476c11ae3347e9cc8eae4b19b7|\
 kindlehf:166f630534f8d794a34e79ea9d6e3666cae84d79a83b4271162372f41dd6b8d1:3f2b2e87e678f69b398b2b7b79ee244d95c2391da551bd9a5643f45b953f859a|\
 kindlepw2:14771bca377b2398952f5c3f8c71cd33295bee656adbb6bb2902d1c057020b43:6892fae532a99d8506628bb7484658db2405fcf865697b3f8dfcc64dce202f4e|\
 kindlehf:6f00df14c027a3a883413525b497e48c2e6b9c784f4fa3c0f97e22d5ac8bda52:8f3781e2974860fc160a6578b776e8d532219bfdaee081482052aa3be17d08c8|\
 kindlehf:2433ebb32aefaeafaced31fa8d4f3cbf7175d3404dfe43dd37ceb7fe330835de:50e78d6862223986402df0cda3903886c62b22a3bf1f2db3e48e836825c4f087|\
 kindlehf:8e5c3b3d3a6360e4f9217d7fba06d3952bb44d278d1c2593842c8b23ff8c7db6:50e78d6862223986402df0cda3903886c62b22a3bf1f2db3e48e836825c4f087|\
 kindlehf:c53d97936c3649a95527d7ee1690e97909b4e06cf2248a24a92c728e50c56b84:cbd050d89398ca700ddc495fc30af9d7163b5c1f474d9acd6933b93f6a00ee65|\
 kindlepw2:cbf57b8f1b83763b56f67a6a4e729429ac84a58df27c798a10ac05e33f1f214f:d983013ddea4e917acf40ca8d1c6cf51326a5d95ef6ec18adae17865f675fe61|\
 kindlehf:4afa36db6a64cdc96ee7fc5290a3fc7fc84b734f04e30329d9ee9cf16f3d3cdc:960f03cdae71b4b98308e91752ac98f6ca958dd2a9c88d0aa74ba6bff5872215|\
 kindlepw2:0dcbe06b1786611f0302406f0c0571159e4bc97a7d5e583028b33458a550eac1:65ebd07659a2c733a784522371f8c381e3bdc94b0d9e756991821c2ff74db4d9|\
 kindlepw2:8d0cce530f8c571cb15df3a3f91a2c6cd03db5705d8115d71b716077e21eccc4:6892fae532a99d8506628bb7484658db2405fcf865697b3f8dfcc64dce202f4e|\
 kindlehf:145a0976154211cee3b9b23e3737a7b5bff3f132f5a541a22e3462896e02a531:964d1d084d2143e157fe7bdc8b73e3818afbbd968b1e80d30b6ede2c329b2f3f|\
 kindlepw2:5e5597c26fe0b72f88f9053c860639bd3039775d998d9466aa779c2004c7b215:f4f19b3ad55c396178467a96b17efeef0a37240d82b46750c050f4feda614d93|\
 kindlepw2:8cc90b160ab7f018d440d5c65133e01485a917be617a17b3ce9eafdcf14cfcd2:e04a644af7a897ea4f9ab4f84bec4ec3547e9dae7a3bdf1fe5afb6324f0fb6e8|\
 kindlehf:d6ef478007a0a8e71c7724af8cb54bad268503928d2f5f85690ffeecc0dc48f4:54107263cc8362b0cf1ac013151f7f68bd9678e588c2f0e8563d96f48c40c035|\
 kindlehf:84ffc0d0fcc5c9bb14032966eacad0a11721c56021aa57ffd102be70e28c86d7:54107263cc8362b0cf1ac013151f7f68bd9678e588c2f0e8563d96f48c40c035)
  case "$MODEL" in Paperwhite1|Basic2026|Colorsoft2) reject_firmware;; esac;;
 *)
  # Anonymous implementation fingerprints make unsupported firmware actionable;
  # a version string alone cannot establish the power/recovery contract.
  reject_firmware;;
esac
fi
for tool in lipc-get-prop lipc-set-prop initctl mount umount kdb flock setsid; do
 type "$tool" >/dev/null 2>&1 || exit 1
done
[ -x "$FS/usr/bin/lua" ]
BASE=
families='platform wario rex duet zelda yoshime3'
[ "$MODEL" != Touch2011 ] || families=yoshi
for family in $families; do
 path="$FS/etc/kdb.src/$family/system/daemon/powerd"
 if [ -d "$path" ]; then
  # Some firmware exposes platform as an alias for its board directory.
  # Two distinct keysets are ambiguous and must still be rejected.
  canonical=$(cd "$path" && pwd -P) || exit 1
  [ -z "$BASE" ] || [ "$BASE" = "$canonical" ] || exit 1
  BASE=$canonical
 fi
done
[ -n "$BASE" ]
for key in KAF_NAME BLANKET_NAME USB_CONFIGURED_EVENT USB_UNCONFIGURED_EVENT; do
 [ -f "$BASE/$key" ] && [ ! -L "$BASE/$key" ] || exit 1
done
case "${1:-}" in
 --check)
  # Byte-check the original route before any takeover, not just at bind time.
  for key in KAF_NAME BLANKET_NAME USB_CONFIGURED_EVENT USB_UNCONFIGURED_EVENT; do
   case "$key" in KAF_NAME) value=com.lab126.kaf;; BLANKET_NAME) value=com.lab126.blanket;; USB_CONFIGURED_EVENT) value=usbConfigured;; USB_UNCONFIGURED_EVENT) value=usbUnconfigured;; esac
   # Check the exact bytes and EOF without invoking firmware utilities.
   printf 'RG002\n40\n<DATA>\n%s' "$value" | "$KL_CORE_FRAMEWORK_TOOL" --equal-bytes "$BASE/$key" - || exit 1
  done
  exit 0;;
 prepare|verify|restore) ;; *) exit 2;;
esac
[ "$#" = 2 ]
KL_CORE_POWER_KAF_FILE="$BASE/KAF_NAME"
KL_CORE_POWER_BLANKET_FILE="$BASE/BLANKET_NAME"
KL_CORE_POWER_USB_IN_FILE="$BASE/USB_CONFIGURED_EVENT"
KL_CORE_POWER_USB_OUT_FILE="$BASE/USB_UNCONFIGURED_EVENT"
export KL_CORE_POWER_KAF_FILE KL_CORE_POWER_BLANKET_FILE KL_CORE_POWER_USB_IN_FILE KL_CORE_POWER_USB_OUT_FILE
# Existing helper validates original bytes, mounts, daemon PID/start time,
# publisher readiness, brightness, and every rollback stage independently.
exec sh "$ROOT/bin/power-session.sh" "$@"
