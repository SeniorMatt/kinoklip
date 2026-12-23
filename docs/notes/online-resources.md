# Online resources: what the services allow

Checked on 2026-12-22 against each service's own pages. Recheck before changing how a
service is used.

## Wikimedia Commons: used (video, photos, audio, SVG)

- Key: none. API: `https://commons.wikimedia.org/w/api.php`.
- A desktop app may use it. It must send a `User-Agent` that names the client and gives a
  contact address or URL ([User-Agent policy](https://foundation.wikimedia.org/wiki/Policy:User-Agent_policy),
  [API etiquette](https://www.mediawiki.org/wiki/API:Etiquette)). Kinoklip sends its name,
  version and public website, nothing about the user.
- Limits: 200 requests a minute for clients with such a User-Agent
  ([rate limits](https://www.mediawiki.org/wiki/Wikimedia_APIs/Rate_limits)). Search can
  also answer `cirrussearch-too-busy-error`; the panel asks again by itself
  after 1, 2, 4 and 8 seconds and only then shows it.
- Licence: per file, in `extmetadata`. Attribution and naming the licence are required for
  CC BY and CC BY-SA; changes to BY-SA work must be shared alike. Commons holds only free
  licences, so none forbid commercial use or changes. The Foundation gives no warranty that
  a file's licence is right
  ([reuse guide](https://commons.wikimedia.org/wiki/Commons:Reusing_content_outside_Wikimedia)).
- Hosts: `commons.wikimedia.org`, `upload.wikimedia.org`, `thumb.wikimedia.org`.

## Openverse: used (photos, audio)

- Key: none needed for anonymous use. API: `https://api.openverse.org/v1/`.
- Terms ([terms of service](https://docs.openverse.org/terms_of_service.html)): respect the
  rate limits, no scraping, no several machines to get round limits, give CC attribution and
  follow the source platform's terms. A user-driven search in an editor is within them.
- Limits ([throttling](https://docs.openverse.org/api/reference/authentication_and_throttling.html);
  the numbers are the API's own `x-ratelimit-*` headers): anonymous 100 requests a minute,
  1000 a day, **but only 10 searches a day** per address. The panel says when the limit is
  reached and when to try again. Registered keys get more; Kinoklip does not register.
- Licence: per item (`license`, `license_version`, `license_url`); includes NC and ND
  licences, which the panel marks. Openverse does not guarantee them.
- Files live at the source platforms, so searches are limited to the sources whose hosts
  Kinoklip allows: Flickr, Wikimedia, Rawpixel, StockSnap (images), Jamendo, Freesound,
  Wikimedia (audio).

## Pexels: used with the user's own key (video, photos)

- Key: required. Each user creates a free account and pastes their own key in Preferences.
  Kinoklip ships no key.
- A desktop app may use the API ([documentation](https://www.pexels.com/api/documentation/)):
  200 requests an hour, 20,000 a month; show a prominent link to Pexels; credit the
  photographer when possible; do not copy Pexels' core functionality (their example is a
  wallpaper app) and do not work around the limits. A search box inside a video editor is
  not a copy of the service.
- [Terms of service](https://www.pexels.com/terms-of-service/): no bulk or automated
  collection, no sharing of one account. The user's own key and searches by hand meet this.
- [Licence](https://www.pexels.com/license/): free to use and change, also commercially,
  no credit required. Not allowed: selling unaltered copies, showing identifiable people in
  a bad light, implying endorsement, republishing on stock or wallpaper sites, using the
  media in a trade mark. The terms also exclude political endorsement. No audio.
- Hosts: `api.pexels.com`, `images.pexels.com`, `videos.pexels.com`.

## Iconify: used (SVG icons and logos)

Checked on 2026-12-23.

- Key: none. API: `https://api.iconify.design` ([documentation](https://iconify.design/docs/api/)):
  `/search` for names, `/<set>/<icon>.svg` for files, with `height` and `color`.
- "It is a public service, servers are free to use." There are limits against abuse, without a
  number. Its main use is loading icons on demand; other use "is a bonus that should not be
  abused". Kinoklip asks only for what a user searches and sees. The server is open source and
  can be self-hosted.
- `limit` is the end of the answer (32 to 999), `start` its beginning, so page 2 is
  `limit=128&start=64`.
- Licence: per icon set, in `collections` of the answer (mostly MIT, Apache 2.0, CC BY 4.0; one
  set is NC). Logos can be trademarks whatever the drawing's licence is.
- Hosts: `api.iconify.design`.

## Not used

Nothing was dropped on terms. Other services were not evaluated.

## Test fixtures (tests/online/data)

- `iconify_svg.json`: a trimmed real answer of 2026-12-23.
- `commons_*.json`: trimmed real answers of 2026-12-22.
- `openverse_audio.json`: the example answer of Openverse's own schema
  (`/v1/schema/`); a live search could not be run that day (daily limit used up).
- `pexels_*.json`: written from the field list in the Pexels documentation; no live search
  was run, because that needs an account.
