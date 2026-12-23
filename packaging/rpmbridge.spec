Name: rpmbridge
Version: @PROJECT_VERSION@
Release: 1%{?dist}
Summary: External RPM sources for DNF5
License: GPL-3.0-or-later AND Apache-2.0 AND BSL-1.0
Source0: %{name}-%{version}.tar.gz
BuildRequires: gcc-c++ cmake ninja-build pkgconf-pkg-config
BuildRequires: dnf5-devel libdnf5-cli-devel libdnf5-devel rpm-devel createrepo_c-devel libcurl-devel
BuildRequires: libxml2-devel zlib-devel glib2-devel openssl-devel re2-devel tomlplusplus-devel gtest-devel
Requires: dnf5
Requires: /usr/bin/setpriv
Provides: dnf5-command(rpmbridge)
Provides: bundled(lexbor) = 3.0.0
Provides: bundled(jsoncons) = 1.10.0

%description
Native libdnf5 plugin for TOML-defined HTTPS sources with local RPM metadata.

%prep
%autosetup

%build
%cmake -G Ninja
%cmake_build

%install
%cmake_install

%check
%ctest

%files
/usr/lib/sysusers.d/rpmbridge.conf
%dir /var/cache/rpmbridge
%dir /var/cache/rpmbridge/work
%dir /var/cache/rpmbridge/approved
%doc README.md docs examples
%license %{_datadir}/licenses/%{name}
%config(noreplace) %{_sysconfdir}/dnf/libdnf5-plugins/rpmbridge.conf
%{_sysconfdir}/rpmbridge
%{_datadir}/rpmbridge
%{_libdir}/librpmbridge-worker.so.0
%{_libdir}/dnf5/plugins/rpmbridge_cmd_plugin.so
%{_libdir}/libdnf5/plugins/rpmbridge.so
%{_libexecdir}/rpmbridge

%changelog
* Wed Dec 23 2026 rpmbridge <build@localhost> - 0.3.0-1
- Expose recent releases to DNF for downgrades, reinstalls and history undo.
- Add source.release_limit and restrict older builds to matching names and architectures.

* Mon Dec 14 2026 rpmbridge <build@localhost> - 0.2.3-1
- Group sources into rpmbridge and rpmbridge-unsigned by signature policy.
- Reuse verified metadata and skip preparation for repository listings.
- Detect conflicting package checksums and download filenames.

* Mon Dec 14 2026 rpmbridge <build@localhost> - 0.2.2-1
- Discover GitHub release assets through HTML pages.
- Respect DNF skip_if_unavailable policy.
- Support explicit approval of RPM checksums before download.

* Sun Dec 13 2026 rpmbridge <build@localhost> - 0.2.1-1
- Build one release RPM per architecture for Fedora 44 and 45.

* Sun Dec 13 2026 Local build <build@localhost> - 0.2.0-2
- Run system workers under rpmbridge and support a minimum release age.

* Sun Dec 13 2026 Local build <build@localhost> - 0.2.0-1
- Native providers and checksums, no Python runtime dependency.

* Sun Dec 13 2026 Local build <build@localhost> - 0.1.0-1
- Initial experimental build for Fedora 45.
