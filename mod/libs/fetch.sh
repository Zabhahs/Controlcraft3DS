#!/bin/sh
# Downloads the mods the build compiles against (not redistributed here) into
# this folder and checks them against Modrinth's SHA-512.
#   sh libs/fetch.sh          every Minecraft version in ../versions
#   sh libs/fetch.sh 26.4     only that one
set -eu
cd "$(dirname "$0")"

get() { # file url sha512
	if [ ! -f "$1" ] || ! echo "$3  $1" | sha512sum -c - >/dev/null 2>&1; then
		curl -fsSL -o "$1" "$2"
		echo "$3  $1" | sha512sum -c -
	fi
}

mc_26_3() {
	get controlify-4.1.0+mc26.3-universal.jar \
		https://cdn.modrinth.com/data/DOUdJVEm/versions/akeyAzcM/controlify-4.1.0%2Bmc26.3-universal.jar \
		b696b722e88d545f84a92547ea7c34988522cc8b4f185c1ca11f2f4ca534e7a0c6622bb114a921d107f3bde8e4f4c480fb7dbc79e5e1a84b57f3c2ca5254f60c
	get yet_another_config_lib_v3-3.9.12+26.3-fabric.jar \
		https://cdn.modrinth.com/data/1eAoo2KR/versions/GAdyZJj9/yet_another_config_lib_v3-3.9.12%2B26.3-fabric.jar \
		1972859c87846bccbb40cd5c13ca82ffd4542d403b22cac49c073ce8dceebbf7e0b100cb2531170fa1c00b887d0559603bc253321e80e54488a40772bb2eef2d
	get modmenu-21.0.3.jar \
		https://cdn.modrinth.com/data/mOgUt4GM/versions/l3vdx2pJ/modmenu-21.0.3.jar \
		571e6426c5b1c1ef948a7d98d42a57c24db115ac95ee9da9cab6a48cd153687fd51d248565ab501b6b042a6fbb436ee362b647a1adac887313f0c36492b6005b
}

mc_26_4() {
	get controlify-4.1.0+mc26.4-universal.jar \
		https://cdn.modrinth.com/data/DOUdJVEm/versions/1u3hz6Zk/controlify-4.1.0%2Bmc26.4-universal.jar \
		514f415c799d41999d58b069d295296fa26ca71ba6eb4a37a3d8c6b38782d634b133e876d967197a51e1fa5097fd5f3255494a41f9cefaa99fae58d66ea9b618
	get yet_another_config_lib_v3-3.9.12+26.4-fabric.jar \
		https://cdn.modrinth.com/data/1eAoo2KR/versions/f3Fh91cl/yet_another_config_lib_v3-3.9.12%2B26.4-fabric.jar \
		f2e93bae197fcdc392d6a1f85e72b1d99f95292931cd453c1194e177330f74423f38e19b8440c9dfcf344402517612c7ba462542ddbfe29cb3026a7e1b423675
	get modmenu-22.0.0-rc.1.jar \
		https://cdn.modrinth.com/data/mOgUt4GM/versions/hlDwy5VJ/modmenu-22.0.0-rc.1.jar \
		b22f11533868624e29e2d5127e683b8f0bc85f1692b40a18c7830f230bb9e5ae4fbb6f25339eef5ce55f15628fd25f75faf45c4620ead34cb5dc666d57984763
}

case "${1:-all}" in
	26.3) mc_26_3 ;;
	26.4) mc_26_4 ;;
	all) mc_26_3; mc_26_4 ;;
	*) echo "unknown Minecraft version: $1" >&2; exit 1 ;;
esac
