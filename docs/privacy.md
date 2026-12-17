---
title: OrbisCast privacy policy
---

# Privacy policy

OrbisCast runs on your own console. It has no servers, collects no analytics and sends nothing to its developers.

## Signing in to Twitch or YouTube

When you choose **Sign in**, OrbisCast asks Twitch or Google for a code, and you approve it on another device. The requests go straight from the console, or from the browser you use Web Studio in, to that service:

- **YouTube** (read-only access): OrbisCast reads your channel name and your channel's stream key, saves the stream address on the console and discards the access token. It does not read or change anything else.
- **Twitch**: OrbisCast reads your stream key, and keeps the sign-in on the console so you can change the stream title and category, create clips and send chat messages from OrbisCast.

The stream key and the Twitch sign-in are stored only on your console, in a file readable only by OrbisCast. They are never sent anywhere except to the service they belong to.

## Removing access

Choosing another destination in OrbisCast removes the sign-in. Everything OrbisCast stores is in the `/data/orbiscast` folder on the console; delete that folder, for example over FTP, to remove it all. You can also revoke access at any time: for Google at [myaccount.google.com/permissions](https://myaccount.google.com/permissions), and for Twitch under Settings › Connections.

OrbisCast's use of information received from Google APIs adheres to the [Google API Services User Data Policy](https://developers.google.com/terms/api-services-user-data-policy), including the Limited Use requirements.

## Contact

Open an issue at [github.com/thedavidweng/orbiscast/issues](https://github.com/thedavidweng/orbiscast/issues).
