---
title: OrbisCast privacy policy
---

# Privacy policy

OrbisCast runs on your own console. It has no servers, collects no analytics and sends nothing to its developers.

## Signing in to Twitch or YouTube

When you choose **Sign in**, OrbisCast asks Twitch or Google for a code, and you approve it on another device. The requests go straight from the console, or from the browser you use Web Studio in, to that service:

- **YouTube** (read-only access): OrbisCast uses YouTube API Services to read your channel name and your channel's stream key. It saves both on the console and discards the access token. It does not read or change anything else.
- **Twitch**: OrbisCast reads your stream key, and keeps the sign-in on the console so you can change the stream title and category, create clips and send chat messages from OrbisCast.

The stream key and the Twitch sign-in are stored only on your console, in a file readable only by OrbisCast. They are never sent anywhere except to the service they belong to.

By signing in with YouTube you agree to the [YouTube Terms of Service](https://www.youtube.com/t/terms). Google's handling of your data is described in the [Google Privacy Policy](https://policies.google.com/privacy).

## Microphone

The microphone is off until you turn it on in OrbisCast. While it is on and you are live on a PS4, OrbisCast adds the sound of your headset or camera microphone to the broadcast. It does not listen when you are not live, and does not save the sound on the console.

## Removing access

Switching between Twitch and YouTube keeps both sign-ins. **Sign out** removes an account from the console. Everything OrbisCast stores is in the `/data/orbiscast` folder on the console; delete that folder, for example over FTP, to remove it all. You can also revoke access at any time: for Google at [Google security settings](https://security.google.com/settings/security/permissions), and for Twitch under Settings › Connections.

OrbisCast's use of information received from Google APIs adheres to the [Google API Services User Data Policy](https://developers.google.com/terms/api-services-user-data-policy), including the Limited Use requirements.

## Contact

For privacy questions or complaints, open an issue at [github.com/thedavidweng/orbiscast/issues](https://github.com/thedavidweng/orbiscast/issues).
