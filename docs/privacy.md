---
title: OrbisCast privacy policy
---

# Privacy policy

OrbisCast runs on your own console. It has no servers, collects no analytics and sends nothing to its developers.

## Signing in to Twitch or YouTube

When you choose **Sign in**, OrbisCast asks Twitch or Google for a code, and you approve it on another device. The requests go straight from the console, or from the browser you use Web Studio in, to that service:

- **YouTube** (read-only access): OrbisCast uses YouTube API Services to read your channel name and your channel's stream key. It saves both on the console and discards the access token. It does not read or change anything else.
- **Twitch**: OrbisCast reads your stream key, and keeps the sign-in on the console so you can change the stream title and category, create clips and send chat messages from OrbisCast.

OrbisCast does not share, sell or transfer this data to anyone else. A stream key and a sign-in are sent only to the service they belong to.

By signing in with YouTube you agree to the [YouTube Terms of Service](https://www.youtube.com/t/terms). Google's handling of your data is described in the [Google Privacy Policy](https://policies.google.com/privacy).

## How your data is protected

- **Sign-in and account requests** to Google, YouTube and Twitch are encrypted in transit with HTTPS (TLS).
- **Broadcasts** use the address the service gives. An address that starts with `rtmps://` is encrypted with TLS. One that starts with `rtmp://`, which sign-in uses for YouTube and Twitch, is not encrypted: the stream key, video and sound travel to the service as plain RTMP.
- **Web Studio** talks to the console over your home network with HTTP, which is not encrypted, and has no password. If you sign in there, the stream key crosses your home network this way. Other devices on the network can open Web Studio and read the saved channel name and Twitch sign-in, so use it only on a network you trust.
- **On the console**, stream keys and sign-ins are kept in files that only the system account OrbisCast runs under can open (mode `0600`). The files are not encrypted.

## How long your data is kept

- **Google access token**: kept in memory only while you sign in, then discarded. It is never saved.
- **YouTube channel name and stream key**: kept on the console until you delete them. They have no expiry date.
- **Twitch sign-in and stream key**: kept on the console until you delete them.

OrbisCast's developers hold no copy, so there is nothing for them to keep or delete. [Removing access](#removing-access) explains how to delete the data on the console.

## Microphone

The microphone is off until you turn it on in OrbisCast. While it is on and you are live on a PS4, OrbisCast adds the sound of your headset or camera microphone to the broadcast. It does not listen when you are not live, and does not save the sound on the console.

## Removing access

Switching between Twitch and YouTube keeps both sign-ins. **Sign out** deletes the account's name, sign-in and saved stream key. If that account was the current destination, its stream address, including the stream key, stays on the console and in use until you choose another destination or delete the folder below.

To delete everything at once, delete the `/data/orbiscast` folder on the console, for example over FTP, and restart the console. That removes every stream key, channel name and sign-in.

You can also revoke access at any time: for Google at [Google security settings](https://security.google.com/settings/security/permissions), and for Twitch under Settings › Connections.

OrbisCast's use of information received from Google APIs adheres to the [Google API Services User Data Policy](https://developers.google.com/terms/api-services-user-data-policy), including the Limited Use requirements.

## Contact

For privacy questions or complaints, open an issue at [github.com/thedavidweng/orbiscast/issues](https://github.com/thedavidweng/orbiscast/issues).
