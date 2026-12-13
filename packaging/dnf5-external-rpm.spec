Name: dnf5-external-rpm
Version: 0.2.0
Release: 1%{?dist}
Summary: External RPM sources for DNF5
License: LicenseRef-Unspecified AND Apache-2.0 AND BSL-1.0
Source0: %{name}-%{version}.tar.gz
BuildRequires: gcc-c++ cmake ninja-build pkgconf-pkg-config
BuildRequires: libdnf5-devel rpm-devel createrepo_c-devel libcurl-devel
BuildRequires: openssl-devel re2-devel tomlplusplus-devel
Requires: dnf5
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
mkdir -p %{buildroot}%{_sysconfdir}/dnf/external-rpm.d

%check
%ctest

%files
%doc README.md docs examples
%license %{_datadir}/licenses/%{name}
%config(noreplace) %{_sysconfdir}/dnf/libdnf5-plugins/external_rpm.conf
%dir %{_sysconfdir}/dnf/external-rpm.d
%{_libdir}/libdnf5/plugins/external_rpm.so
%{_libexecdir}/dnf5-external-rpm

%changelog
* Sun Dec 13 2026 Local build <build@localhost> - 0.2.0-1
- Native providers and checksums, no Python runtime dependency.

* Sun Dec 13 2026 Local build <build@localhost> - 0.1.0-1
- Initial experimental build for Fedora 45.
