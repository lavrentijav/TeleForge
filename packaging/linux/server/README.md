# TeleForge на Linux-сервере

Сервис запускает существующий Linux-клиент в приватном Xvfb без физического
дисплея и активного подключения по SSH. При первом запуске авторизуйтесь
через графический интерфейс. После этого сервис использует сохранённую
сессию из своего профиля.

## Установка

1. Подготовьте отдельного непривилегированного пользователя на Linux с
   пользовательским systemd, `xvfb-run` в `/usr/bin`, `Xvfb` и `xauth`,
   а также зависимостями Linux-сборки TeleForge, включая Qt xcb.
   Администратор сервера один раз включает `loginctl enable-linger USER`.
2. Подготовьте Linux ELF для архитектуры сервера. Скрипт
   `teleforge_linux_build.sh x86_64 Debug` использует Docker centos_env
   и складывает бинарник в `out-linux-x64/Debug/bin/TeleForge` либо
   `out-linux-x64/Debug/TeleForge`. Сборку запускайте в отдельной копии,
   поскольку текущий скрипт заменяет каталог `out`. В текущем скрипте
   сборка aarch64 завершается заранее.
3. На машине установки проверьте ключ сервера по доверенному каналу и
   добавьте его в `known_hosts`. Передайте явный SSH-адрес. Для другого
   порта используйте алиас из `~/.ssh/config`.

```sh
bash packaging/linux/server/install.sh USER@HOST /path/to/TeleForge
```

Перед обновлением остановите и отключите сервис командой
`systemctl --user disable --now teleforge.service`, затем повторите установку.
Установщик проверяет SHA-256 перед заменой бинарника, не запускает сервис
и не включает его автозапуск. Установщик передаёт только бинарник и
сохраняет существующий профиль в `~/.local/share/teleforge-server/profile`.
Каталог профиля имеет права `0700`.

## Откат

Предыдущая сборка сохраняется рядом как `TeleForge.prev` (хранится ровно
одна). Откат без повторной выгрузки бинарника:

```sh
base="$HOME/.local/share/teleforge-server"
systemctl --user stop teleforge.service
mv -fT "$base/TeleForge.prev" "$base/TeleForge"
systemctl --user start teleforge.service
```

## Секреты

Пароли не хранятся в unit-файле. Установщик создаёт
`~/.local/share/teleforge-server/server.env` с правами `0600` и подключает его
через `EnvironmentFile=-.../server.env`; отсутствие файла не мешает запуску.
Имена переменных в шаблоне заготовлены на будущее: сам клиент сейчас читает
пароль БД и пароль архива из своего хранилища (DPAPI/`ProtectSecret`),
поэтому держите там только то, что начнёт читать новая сборка.

## Здоровье и логи

```sh
systemctl --user is-active teleforge.service
systemctl --user show teleforge.service --property=NRestarts,ActiveState
journalctl --user -u teleforge.service --since '-1 hour' -p warning --no-pager
journalctl --user -u teleforge.service -n 100 --no-pager
```

Логи идут в journald, а не в файл в профиле, поэтому рост ограничивается
политикой журнала хоста (`/etc/systemd/journald.conf`, `SystemMaxUse`).
Если профиль растёт, проверяйте `data.tforge` и каталог
`peer_archive/userpics` в `~/.local/share/teleforge-server/profile`.

Сервис не проверяет доступность Telegram и туннеля к базе сам. Признаки
проблемы: `NRestarts` растёт, в журнале повторяются ошибки подключения к
PostgreSQL или `Channel Error` от Telegram.

## Первый вход

Подключитесь выделенным пользователем с рабочим и доверенным SSH X11
forwarding (`ssh -Y USER@HOST` с локальным X-сервером и серверным xauth).
В открывшейся SSH-сессии выполните следующие команды.

```sh
systemctl --user stop teleforge.service
base="$HOME/.local/share/teleforge-server"
(umask 077; QT_QPA_PLATFORM=xcb "$base/TeleForge" -workdir "$base/profile")
```

Войдите в Telegram через открывшееся окно. Если настроен локальный
код-пароль профиля, после холодного старта потребуется его разблокировка.
Штатно закройте клиент и запустите сервис.

```sh
# Только если нужен запуск при загрузке: systemctl --user enable teleforge.service
systemctl --user start teleforge.service
systemctl --user is-active teleforge.service
systemctl --user status --no-pager teleforge.service
journalctl --user -u teleforge.service -n 50 --no-pager
```

Статус systemd показывает состояние процесса, а авторизацию и
доступность Telegram нужно проверить отдельно. systemd перезапускает
процесс после сбоя с задержкой в пять секунд и ограничивает частые
перезапуски. Приложение также может писать собственный журнал в профиль.

## Зависимость от Qt

`Core::Sandbox` создаёт `QApplication`, а `Core::Application`
создаёт `Window::Controller`. В отсутствие сессии
`Window::Controller::setupIntro()` запускает экран входа. Для
нативного headless-режима нужны отдельная точка запуска, жизненный цикл
аккаунта без окон и интерфейс для прохождения входа, 2FA и
разблокировки профиля. Xvfb даёт существующей точке запуска нужный
дисплей, а вход выполняется в штатном окне.
