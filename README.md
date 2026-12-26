<a id="readme-top"></a>
<!-- best-readme-template -->
<div align="center">

<h1 align="center">C&C Generals: Zero Hour на Linux (Vulkan / Wayland / X11)</h1>

<p align="center">
  C&C Generals: Zero Hour нативно на Linux (Vulkan / Wayland / X11) на основе CnCGeneralsZH-Reforged: сборка, замеры X11 vs Wayland, заметки по рендеру. Игровые файлы — свои.
  <br />
  <br />
  <a href="https://github.com/Bezooom/CnCGeneralsZH-Linux/tree/HEAD/docs"><strong>Документация »</strong></a> · <a href="https://github.com/Bezooom/CnCGeneralsZH-Linux/issues/new?labels=bug">Сообщить об ошибке</a> · <a href="https://github.com/Bezooom/CnCGeneralsZH-Linux/issues/new?labels=enhancement">Предложить улучшение</a> · <a href="README_EN.md">English</a>
</p>

<p align="center">
  <a href="https://github.com/Bezooom/CnCGeneralsZH-Linux/blob/HEAD/LICENSE.md"><img src="https://img.shields.io/badge/License-GPL--3.0%20%2B%20EA%20terms-blue?style=for-the-badge" alt="License" /></a>
  <a href="https://github.com/Bezooom/CnCGeneralsZH-Linux/stargazers"><img src="https://img.shields.io/github/stars/Bezooom/CnCGeneralsZH-Linux?style=for-the-badge" alt="Stars" /></a>
  <a href="https://github.com/Bezooom/CnCGeneralsZH-Linux/commits"><img src="https://img.shields.io/github/last-commit/Bezooom/CnCGeneralsZH-Linux?style=for-the-badge" alt="Last commit" /></a>
  <a href="https://github.com/Bezooom/CnCGeneralsZH-Linux/issues"><img src="https://img.shields.io/github/issues/Bezooom/CnCGeneralsZH-Linux?style=for-the-badge" alt="Issues" /></a>
</p>

</div>

<details open>
<summary><b>📑 Содержание</b></summary>

- [📖 О проекте](#-о-проекте)
- [🗺️ Ландшафт открытых проектов](#-ландшафт-открытых-проектов)
- [📦 Модель распространения (как у OpenRA)](#-модель-распространения-как-у-openra)
- [🔬 Инженерные заметки: замеры и оптимизации](#-инженерные-заметки-замеры-и-оптимизации)
- [✅ Текущий прогресс](#-текущий-прогресс)
- [🧱 Технологии (Built With)](#-технологии-built-with)
- [🚀 Как запустить игру на Linux](#-как-запустить-игру-на-linux)
- [🤝 Взаимодействие с апстримом (Upstream Collaboration)](#-взаимодействие-с-апстримом-upstream-collaboration)
- [🙏 Основано на / благодарности](#-основано-на--благодарности)
- [🗺️ Дорожная карта](#-дорожная-карта)
- [🤝 Участие в разработке](#-участие-в-разработке)
- [📄 Лицензия](#-лицензия)
- [📬 Контакты](#-контакты)

</details>

## 📖 О проекте

> **Нативный запуск легендарной RTS на Linux без Wine и Proton: ландшафт открытых проектов, модель распространения OpenRA (Bring-Your-Own-Assets) и инженерные заметки по оптимизации рендера.**

**Проверено на тестовой системе: Ubuntu 24.04 LTS, x86_64, NVIDIA GeForce RTX 3090 24 GB, X11 / Wayland.**

![Platform](https://img.shields.io/badge/Platform-Linux%20x86__64%20%7C%20Steam%20Deck-blue)
![Renderer](https://img.shields.io/badge/Renderer-Vulkan%20%7C%20Wayland%20%2F%20X11-brightgreen)
![Model](https://img.shields.io/badge/Distribution-OpenRA%20Style%20%28BYOG%29-orange)
![Hardware](https://img.shields.io/badge/Tested%20on-RTX%203090-purple)
[![License: GPL-3.0](https://img.shields.io/badge/License-GPL--3.0%20%2B%20EA%20terms-blue)](LICENSE.md)

[English Version](README_EN.md)

---

## 🗺️ Ландшафт открытых проектов

После того как Electronic Arts в 2025 году открыла исходный код *Command & Conquer: Generals* и дополнения *Zero Hour* под лицензией GPL v3 (с дополнительными условиями EA), сообщество развивает два ключевых проекта:

| Проект | Назначение | Рендерер и платформы | Ссылка |
| :--- | :--- | :--- | :--- |
| **Zero Hour Reforged** | Канонический осовремененный движок: 64-бит, Direct3D 11 / Vulkan / Metal, умный AI, встроенный сетевой клиент, пакеты под Linux и macOS. | Windows (D3D11), macOS (Metal + SDL3), **Linux / Steam Deck (Vulkan + SDL3)** | [olcayseygan/CnCGeneralsZH-Reforged](https://github.com/olcayseygan/CnCGeneralsZH-Reforged) |
| **Generals Game Code** | Общественный проект модернизации и очистки кодовой базы C++20, поддержка Visual Studio 2022 и кроссплатформенной сборки (Docker). | Windows, Linux (сборка/инструменты) | [TheSuperHackers/GeneralsGameCode](https://github.com/TheSuperHackers/GeneralsGameCode) |
| **Этот репозиторий** | Инженерный навигатор по нативному запуску на Linux: профилирование узких мест, замеры в сессиях X11 и Wayland, анализ производительности и предложения в апстрим. | Рабочее дерево Linux-порта на основе Reforged (код и история апстрима) + замеры и заметки | [Bezooom/CnCGeneralsZH-Linux](https://github.com/Bezooom/CnCGeneralsZH-Linux) |

---

## 📦 Модель распространения (как у OpenRA)

В играх с открытым движком (OpenRA, fheroes2, GZDoom, DXX-Rebirth) действует строгое разделение между кодом и ассетами:

1. **Исходный код движка** открыт под лицензией GPL v3. Его можно свободно собирать, модифицировать и распространять.
2. **Игровые ресурсы** (`.big`-архивы, текстуры, 3D-модели, звуки, музыка, карты и ролики) защищены авторским правом Electronic Arts. Репозиторий **не содержит** проприетарных файлов игры.
3. **Модель «Bring Your Own Game» (BYOG)**:
   - Игрок легально приобретает копию игры (например, *Command & Conquer: The Ultimate Collection* в Steam или EA App, либо использует оригинальные диски).
   - Пакет игры (Flatpak/Flathub, AppImage, `.deb`) устанавливает только скомпилированный бинарный файл движка.
   - При первом запуске движок находит папку с игрой автоматически через библиотеки Steam (`~/.local/share/Steam/steamapps/common/...`) либо предлагает выбрать каталог с Zero Hour вручную.
   - Оригинальные `.big`-файлы монтируются исключительно для чтения.

---

## 🔬 Инженерные заметки: замеры и оптимизации

В ходе локального профилирования рендера Command & Conquer Generals Zero Hour на тестовом стенде (Ubuntu 24.04, NVIDIA GeForce RTX 3090 24 GB) были изолированы ключевые факторы производительности:

### 1. Задержка презентации: Wayland и X11

При запуске клиента в сессии Wayland через прослойку XWayland зафиксирована существенная задержка передачи кадров:

| Метрика | Сессия Wayland (XWayland) | Чистая сессия X11 | Разница |
| :--- | :--- | :--- | :--- |
| Время кадра (`total`) | ~78–135 мс | **11.1 мс** | Ускорение в **7–12 раз** |
| Задержка `vkQueuePresentKHR` | 40–62 мс | **0.05 мс** (47–52 мкс) | Снижение задержки в **800 раз** |
| CPU draw-путь | 13–52 мс | **8.6 мс** | Быстрее в 2–6 раз |
| Частота кадров в HUD | 7–13 FPS | **20 FPS** (время кадра 11.1 мс) | Плавный отклик |

**Вывод**: в сессии Wayland замеренная задержка презентации стабильно составляла 40–62 мс, тогда как в X11 падала до 0.05 мс (наиболее вероятная причина – накладные расходы очередей XWayland-композитора). Для минимальной задержки на пути XWayland рекомендуется сессия X11; нативный Wayland-бэкенд добавлен отдельно (см. примечание ниже).

---

> **Обновление:** в форк добавлен нативный Wayland-бэкенд (`xdg-shell` и Vulkan-поверхность Wayland, коммит `92ebc104`). Замеры ниже относятся к пути XWayland; нативный Wayland после исправления лимитера FPS показал 39-46+ FPS в тестовом окне.

### 2. Отсечение тайлов рельефа по пирамиде видимости (Frustum Culling)

В цикле отрисовки рельефа тайлы карты перебирались целиком на каждом шейдерном проходе без предварительной проверки видимости камерой:

| Параметр | Без отсечения | С отсечением AABB по `Cull_Box` | Эффект |
| :--- | :--- | :--- | :--- |
| Вызовов отрисовки на кадр | 1380 → 771 | **432** | Минус **948 вызовов** |
| Вызовов рельефа (`catTerrain`) | 624 → 508 | **172** | Сокращение на **72%** |
| Время CPU на draw | 52 мс | **14.6 мс** | Экономия **37 мс** на кадр |
| Время кадра | 134 мс | **81 мс** (Wayland) / **11 мс** (X11) | Чистая прибавка производительности |

**Решение**: проверка ограничивающего параллелепипеда тайла рельефа (с полным диапазоном высот карты) через `CameraClass::Cull_Box()` в базовом цикле и в дополнительных проходах. Экспериментальный патч отсечения тайлов рельефа по камере (описан ниже в предложениях для апстрима).

---

### 3. Батчинг двумерного интерфейса по страницам текстурных атласов

Оригинальный интерфейс сбрасывал двумерный рендер при каждой смене объекта изображения:

- Оптимизация `same2DTexture()`: батч остаётся открытым для разных объектов `Image`, если они используют один и тот же файл текстуры (одинаковую страницу атласа).
- Охват `winRepaint()`: проход отрисовки всех окон держится в едином батче, исключая холостые переключения состояний между кнопками и глифами шрифтов.
- Сокращение вызовов: с 1380 до 885 вызовов на кадр в тестовой сцене.

---

### 4. Исправление заливки цветом игрока («цветофильтр» на карте)

- **Симптом**: Рельеф в игре заливался прямоугольной цветной дымкой (красной у Китая, синей у США, фиолетовой у GLA).
- **Причина**: Функция `W3DScene::renderStenciledPlayerColor()` рисует полноэкранный квад в цвете локального игрока и маскирует его трафаретным буфером (stencil) поверх перекрытых объектов. В Vulkan-пайплайне трафаретный тест не был сконфигурирован, в результате чего квад рисовался без маски на весь тактический вид.
- **Решение**: Вызов `DX8Wrapper::Has_Stencil()` на Linux возвращает `false`, что направляет движок по штатному нетрафаретному пути `flushOccludedObjects()`.

---

### 5. Полноцветная миникарта и 24-битные поверхности

- **Симптом**: Чёрная миникарта у США при старте матча.
- **Причина**: Выбор формата текстуры радара предпочитал 24-битный `R8G8B8` (3 байта на пиксель), тогда как функция `SurfaceClass::Draw_Pixel()` обрабатывала только 1, 2 и 4 байта (запись пикселей рельефа была пустым действием).
- **Решение**: Добавление 3-байтового регистратора BGR в `Draw_Pixel()` и приоритизация 32-битного формата `X8R8G8B8` в списке форматов радара.

---

## ✅ Текущий прогресс

Текущее состояние форка коротко; подробный список с коммитами, проверками и ограничениями - в [docs/PROGRESS.md](docs/PROGRESS.md).

- **Платформа:** нативный Vulkan-бэкенд из [zero-hour-remake](https://github.com/asafb2k/zero-hour-remake), нативное окно Wayland (`xdg-shell`) и Vulkan-поверхность Wayland; X11-путь остаётся запасным. Убран принудительный лимит 30 FPS, добавлена опция `FPSLimit`.
- **Графика remake:** портированы эффекты, состояния моделей, HLOD/LOD, шасси, гусеницы и half-track belts; смерти и руины сохраняют оригинальные модели и анимации вместо подмены целой remake-моделью.
- **Русский язык:** полный `Generals.str` на 6685 ключей без 3-байтовых символов; русские speech/sounds из community-пака, 44 отсутствовавшие реплики озвучены Qwen3-TTS; музыка - 4 трека ACE Music Flash, исправлено воспроизведение MP3 с ID3.
- **Options и HUD:** пересобрано меню из 7 вкладок с тёмным фоном и русскими вкладками; возвращены прокрутка у края окна, поворот камеры на 45°, перетаскивание строем, курсоры союзников, скорость анимации меню, счётчик HUD и лимит FPS. HUD показывает компактную строку времени, `Гц`, `FPS` и локализованный лимит юнитов.
- **Ввод и подсказки:** исправлены квадраты в подсказках на карте (wide-format на glibc) и стрелки камеры (конфликт DIK-кодов с `<linux/input-event-codes.h>`).
- **Экран загрузки:** новый тёмный тактический фон, сгенерированный Qwen-Image 2.1; старые синие панели-сетки заменены, логотип фракции, ростер, миникарта и прогресс остались на месте.
- **Проверки:** `ctest --test-dir GeneralsMD/build-linux -j8` - 35/35 на момент последней проверки кода; сборка и загрузочный экран проверены в игре.
- **Пока не сделано:** полный редизайн HUD и командной панели, замена шрифта (остаётся Liberation Sans), атлас кнопок/панелей меню, экраны загрузки кампании, победы и поражения.

## Благодарности за графику и звук

- **asafb2k и проект [zero-hour-remake](https://github.com/asafb2k/zero-hour-remake)** - спасибо за графику, модели, эффекты, аудио, PBR-текстуры и Vulkan-бэкенд. Из релиза `v0.1.0` используются `Remake*.big` (подключаются отдельным модом, не входят в репозиторий); Vulkan-бэкенд и часть кода портированы в Linux-слой (`860327d1`, `c60e3af6`, `39318290`, `3e8787f0`, `fab5f12f`). Проект распространяется под GPL-3.0-or-later с дополнительными условиями EA.
- **TheSuperHackers** - [GeneralsRussianLoca](https://github.com/TheSuperHackers/GeneralsRussianLoca) стала основой русской локализации и озвучки.
- **ACE Music Flash** - четыре сгенерированных трека для меню, США, Китая и GLA.
- **Qwen3-TTS VoiceDesign и Qwen-Image 2.1 (ComfyUI)** - озвучка отсутствовавших реплик и новый фон экрана загрузки.

## 🧱 Технологии (Built With)

<p>
<img src="https://img.shields.io/badge/C%2B%2B-17-00599C?style=for-the-badge&logo=cplusplus&logoColor=white" alt="C++" />
<img src="https://img.shields.io/badge/Vulkan-1.1-AC162C?style=for-the-badge&logo=vulkan&logoColor=white" alt="Vulkan" />
<img src="https://img.shields.io/badge/Wayland%20%2F%20X11-1D4ED8?style=for-the-badge" alt="Wayland / X11" />
<img src="https://img.shields.io/badge/CMake-build-064F8C?style=for-the-badge&logo=cmake&logoColor=white" alt="CMake" />
<img src="https://img.shields.io/badge/Linux-x86__64-FCC624?style=for-the-badge&logo=linux&logoColor=white" alt="Linux" />
</p>

## 🚀 Как запустить игру на Linux

### Вариант 1. Готовые пакеты из апстрима Reforged (рекомендуется)

1. Установите оригинальную игру в Steam (*Command & Conquer: The Ultimate Collection*).
2. Скачайте свежий релиз из [репозитория Reforged](https://github.com/olcayseygan/CnCGeneralsZH-Reforged/releases/latest) (доступны AppImage, Flatpak, `.deb`, `.rpm`, Arch).
3. При запуске укажите путь к каталогу с файлами игры (или позвольте движку найти библиотеку Steam автоматически).
4. **Рекомендация по сессии**: выбирайте сессию «GNOME on Xorg» / X11 на экране входа для минимальной задержки презентации.

### Вариант 2. Сборка из исходников

```bash
# Клонирование канонического апстрима с Vulkan/SDL3 бэкендом
git clone https://github.com/olcayseygan/CnCGeneralsZH-Reforged.git
cd CnCGeneralsZH-Reforged

# Сборка на Linux
./build-linux.sh Release generals
```

---

## 🤝 Взаимодействие с апстримом (Upstream Collaboration)

Наблюдения и оптимизации передаются в канонический репозиторий Reforged:

- [ ] Terrain tile frustum culling: отсечение невидимых тайлов рельефа в `HeightMap.cpp` по пирамиде видимости камеры (`Cull_Box`)
- [ ] UI texture batching (`same2DTexture`)
- [ ] Stenciled player color guard (`Has_Stencil() = false` fallback)
- [ ] 24-bit BGR `Draw_Pixel` support

---

## 🙏 Основано на / благодарности

- **Electronic Arts** — исходный код *Command & Conquer: Generals* и *Zero Hour*, открытый в 2025 году под GPL v3 с дополнительными условиями EA: [electronicarts/CnC_Generals_Zero_Hour](https://github.com/electronicarts/CnC_Generals_Zero_Hour).
- **Olcay Seygan** — проект [CnCGeneralsZH-Reforged](https://github.com/olcayseygan/CnCGeneralsZH-Reforged) (64-бит, Vulkan / Metal / D3D11, SDL3). Этот репозиторий основан на его дереве и сохраняет его историю коммитов; большая часть кода движка — его работа и работа сообщества.
- **TheSuperHackers** — [GeneralsGameCode](https://github.com/TheSuperHackers/GeneralsGameCode), модернизация кодовой базы.
- **asafb2k и [zero-hour-remake](https://github.com/asafb2k/zero-hour-remake)** - графика, модели, эффекты, аудио, PBR-текстуры и Vulkan-бэкенд (подробности в разделе «Благодарности за графику и звук»).
- **TheSuperHackers** - [GeneralsRussianLoca](https://github.com/TheSuperHackers/GeneralsRussianLoca), основа русской локализации и озвучки.
- **ACE Music Flash; Qwen3-TTS и Qwen-Image 2.1** - сгенерированная музыка, русские реплики и фон загрузочного экрана.
- Мой вклад (Bezooom): Linux-сборка и проверка на Ubuntu 24.04, замеры X11 / Wayland, заметки по рендеру, документация и предложения в апстрим (список выше).

---

## 🗺️ Дорожная карта

- [ ] Отправить предложения из раздела «Взаимодействие с апстримом» в CnCGeneralsZH-Reforged
- [ ] Автопроверка сборки на Linux в GitHub Actions

Полный список задач и идей — в [issues](https://github.com/Bezooom/CnCGeneralsZH-Linux/issues).

## 🤝 Участие в разработке

Вклад в проект приветствуется. Если есть идея, как сделать лучше, откройте issue или pull request:

1. Сделайте форк репозитория
2. Создайте ветку (`git checkout -b feature/my-idea`)
3. Сделайте коммит (`git commit -m 'feat: my idea'`)
4. Отправьте ветку (`git push origin feature/my-idea`)
5. Откройте pull request

Подробные правила: [CONTRIBUTING.md](CONTRIBUTING.md).

## 📄 Лицензия

- Весь код в репозитории распространяется под **GPL v3 с дополнительными условиями EA** — см. [LICENSE.md](LICENSE.md). Это касается и моих изменений.
- Игровые ресурсы (`.big`-архивы, текстуры, звуки, карты) не входят в репозиторий и принадлежат Electronic Arts.
- Проект носит исследовательский характер и не аффилирован с Electronic Arts. Товарные знаки Command & Conquer и Generals принадлежат Electronic Arts Inc.

## 📬 Контакты

**Павел Наумов** (Bezooom) — [naumovai.ru](https://naumovai.ru) · [X @Bezooooom](https://x.com/Bezooooom) · naumov122@gmail.com

Проект: [https://github.com/Bezooom/CnCGeneralsZH-Linux](https://github.com/Bezooom/CnCGeneralsZH-Linux)

<p align="right">(<a href="#readme-top">наверх</a>)</p>
