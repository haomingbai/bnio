# Release Packages

## Fedora 45 and unsigned RPMs

The release workflow distributes unsigned RPMs. Fedora 45 ships RPM 6.1
with `_pkgverify_level=all` by default. A direct `rpm -i` transaction can fail
with `does not verify: no signature` even if the SHA-256 checksum matches.

DNF5 has a separate `localpkg_gpgcheck` setting for local package files.
Check the effective settings without changing them.

```sh
rpm --eval '%{_pkgverify_level}'
dnf5 --dump-main-config | grep '^localpkg_gpgcheck'
```

If your system requires signed packages, use a package signed by a trusted
maintainer or [build from source](build.md).

## Verify downloads

Download both packages for your format and the corresponding checksum file
from the same release. Run the matching command in the download directory.

| Format | Command |
|---|---|
| DEB | `sha256sum -c SHA256SUMS.deb` |
| RPM | `sha256sum -c SHA256SUMS.rpm` |

Both files should report `OK`. These checks detect download corruption.
Checksums distributed alongside the packages cannot authenticate the publisher.
