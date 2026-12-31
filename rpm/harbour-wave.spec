Name:       harbour-wave
Summary:    Unofficial Spotify client for Sailfish OS
Version:    0.2.10
Release:    1
License:    GPL-3.0-or-later
Source0:    %{name}-%{version}.tar.bz2
Requires:   sailfishsilica-qt5 >= 0.10.9
Requires:   amber-qml-plugin-mpris
BuildRequires:  pkgconfig(sailfishapp) >= 1.0.2
BuildRequires:  pkgconfig(Qt5Core)
BuildRequires:  pkgconfig(Qt5DBus)
BuildRequires:  pkgconfig(Qt5Qml)
BuildRequires:  pkgconfig(Qt5Quick)
BuildRequires:  pkgconfig(Qt5Network)
BuildRequires:  desktop-file-utils

%description
Wave is an unofficial Spotify client for Sailfish OS. It shows what is
playing and controls Spotify Connect playback. It is not affiliated with
Spotify, and it requires a Spotify Premium account.

%prep
%setup -q -n %{name}-%{version}

%build
%qmake5 VERSION=%{version}
%make_build

%install
%qmake5_install

desktop-file-install --delete-original \
    --dir %{buildroot}%{_datadir}/applications \
    %{buildroot}%{_datadir}/applications/*.desktop

install -d %{buildroot}/usr/lib/systemd/user/user-session.target.wants
ln -s ../harbour-wave-car.service \
    %{buildroot}/usr/lib/systemd/user/user-session.target.wants/harbour-wave-car.service

%post
systemctl-user daemon-reload >/dev/null 2>&1 || :
systemctl-user restart harbour-wave-car.service >/dev/null 2>&1 || :

%preun
if [ "$1" = 0 ]; then
    systemctl-user stop harbour-wave-car.service >/dev/null 2>&1 || :
fi

%files
%defattr(-,root,root,-)
%{_bindir}/%{name}
%{_datadir}/licenses/%{name}
%{_datadir}/%{name}
%{_datadir}/applications/%{name}.desktop
/usr/lib/systemd/user/harbour-wave-car.service
/usr/lib/systemd/user/user-session.target.wants/harbour-wave-car.service
%{_datadir}/icons/hicolor/*/apps/%{name}.png
