"""Max cloud dependencies. No ADB, mounting, package changes or device writes."""
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import unittest

SCRIPTS = Path(__file__).resolve().parents[1]
CLOUD = {
    "com.yandex.io.sdk",
    "com.yandex.tv.services",
    "com.yandex.tv.services.platform",
    "com.yandex.tv.services.privileged",
}


def shell_block(script, variable):
    raw = (SCRIPTS / script).read_text(encoding="utf-8-sig")
    match = re.search(rf"(?m)^\s*\${re.escape(variable)} = [^\n]*@'\n(.*?)\n'@", raw, re.S)
    if not match:
        raise AssertionError(f"Shell block {variable} not found")
    return match[1]


def deploy_block():
    return shell_block("deploy.ps1", "disableLog")


def image_block(part):
    return shell_block("build_service_images.ps1", f"{part}PatchScript")


class MaxCloudPackages(unittest.TestCase):
    def test_existing_packages_are_excluded(self):
        block = deploy_block()
        disabled = set(block.split('PKGS_DISABLE="', 1)[1].split('"', 1)[0].split())
        self.assertTrue({"com.yandex.tv.home", "com.yandex.tv.alice"} <= disabled)
        self.assertFalse(CLOUD & disabled)
        self.assertNotIn("for crit in", block)
        self.assertNotIn("pm enable", block)
        self.assertNotIn("pm grant", block)
        self.assertNotIn("pm revoke", block)

    def test_max_rom_keeps_cloud_in_both_partitions(self):
        for part, protected, old_ui in (
            ("vendor", ("priv-app/YandexTvServices",), "app/YandexTvAlice"),
            ("system", ("system/priv-app/ServicesIosdk",
                        "system/priv-app/YandexTvPlatformServices",
                        "system/priv-app/YandexTvPrivilegedServices"), "system/app/YandexTvHome"),
        ):
            with self.subTest(part=part):
                block = image_block(part).replace("\\\n", " ")
                remove = []
                for line in block.splitlines():
                    if line.strip().startswith("rm -rf "):
                        remove.extend(shlex.split(line)[2:])
                self.assertIn(f"$MNT/{old_ui}", remove)
                for folder in protected:
                    apk_dir = f"$MNT/{folder}"
                    for entry in remove:
                        root = entry.split("*", 1)[0].rstrip("/")
                        self.assertFalse(apk_dir == root or apk_dir.startswith(root + "/")
                                         or root.startswith(apk_dir + "/"), (part, root, apk_dir))

    @unittest.skipUnless(shutil.which("sh"), "POSIX shell needed")
    def test_embedded_shell_parses_without_execution(self):
        for block in (deploy_block(), image_block("system"), image_block("vendor")):
            subprocess.run(["sh", "-n"], input=block, text=True, check=True)

    @unittest.skipUnless(shutil.which("sh"), "POSIX shell needed")
    def test_restored_upstream_list_cannot_reach_package_operations(self):
        # Exercise only the actual guard. Replace everything that would
        # interrogate or alter Android with printing the surviving names.
        guard = deploy_block().split("for p in $PKGS_DISABLE; do", 1)[1].split("apk_path=", 1)[0]
        self.assertIn('case "$p" in', guard)
        names = sorted(CLOUD) + ["com.yandex.tv.home", "com.yandex.tv.alice"]
        result = subprocess.run(["sh", "-c", 'for p do\n' + guard + 'printf "%s\\n" "$p"\ndone',
                                 "_", *names], text=True, check=True, capture_output=True)
        self.assertEqual(result.stdout.splitlines(), names[-2:])

    @unittest.skipUnless(shutil.which("sh"), "POSIX shell needed")
    def test_inactive_or_missing_packages_are_reported_but_left_untouched(self):
        checks = "for cloud in " + deploy_block().split("for cloud in ", 1)[1]
        for missing in ("", "com.yandex.io.sdk", "com.yandex.tv.services"):
            # pm's filter is a substring search. The platform package alone
            # must not masquerade as an enabled TV Services installation.
            available = "".join(f"package:{name}\r\n" for name in sorted(CLOUD) if name != missing)
            result = subprocess.run(["sh", "-c", 'pm() { printf "%s" "$enabled"; }\n' +
                                     'enabled=$1\n' + checks, "_", available],
                                    text=True, check=True, capture_output=True)
            self.assertEqual(len(result.stdout.splitlines()), int(bool(missing)))
            if missing:
                self.assertIn(missing, result.stdout)


if __name__ == "__main__":
    unittest.main()
