// Twitch and YouTube sign-in with the OAuth device flow, shared by the console app, the quick
// menu and Web Studio. Both are public installed-app clients: Twitch's has no secret. The Google
// "TV and Limited Input" client is filled in by scripts/build-release.sh.
// Runs in the PS4 browser (Safari 11 era), so it stays ES5.
var OrbisAuth = (function(){
  var TWITCH_ID = 'npgqf9b5ajt2lm98fa1a1oan8a11ba';
  var GOOGLE_ID = '@ORBISCAST_GOOGLE_CLIENT_ID@';
  var GOOGLE_SECRET = '@ORBISCAST_GOOGLE_CLIENT_SECRET@';
  var GRANT = 'urn:ietf:params:oauth:grant-type:device_code';
  var SERVICES = {
    Twitch: {device:'https://id.twitch.tv/oauth2/device', token:'https://id.twitch.tv/oauth2/token',
      params:{client_id:TWITCH_ID, scopes:'channel:read:stream_key channel:manage:broadcast clips:edit user:write:chat'}},
    YouTube: {device:'https://oauth2.googleapis.com/device/code', token:'https://oauth2.googleapis.com/token',
      params:{client_id:GOOGLE_ID, scope:'https://www.googleapis.com/auth/youtube.readonly'}, secret:GOOGLE_SECRET}
  };
  var MESSAGES = {
    access_denied:'Sign-in was declined.', authorization_denied:'Sign-in was declined.',
    expired:'The code expired. Sign in again to get a new one.',
    no_channel:'This Google account has no YouTube channel.',
    no_key:'This channel has no stream key yet. Open YouTube Studio › Go live once, then sign in again.',
    liveStreamingNotEnabled:'Live streaming isn\'t turned on for this channel. Turn it on at youtube.com/features, then sign in again.'
  };

  function form(o){ return Object.keys(o).map(function(k){ return encodeURIComponent(k) + '=' + encodeURIComponent(o[k]); }).join('&'); }
  function postForm(url, o){
    return fetch(url, {method:'POST', headers:{'Content-Type':'application/x-www-form-urlencoded'}, body:form(o)})
      .then(function(r){ return r.json(); });
  }
  function getJSON(url, headers){
    return fetch(url, {headers:headers}).then(function(r){
      return r.json().then(function(j){
        if(r.ok) return j;
        var reason = j.error && j.error.errors && j.error.errors[0] && j.error.errors[0].reason;
        throw new Error(reason || 'http_' + r.status);
      });
    });
  }
  function fail(code){ return Promise.reject(new Error(code)); }

  function twitchAccount(t){
    var h = {'Authorization':'Bearer ' + t.access_token, 'Client-Id':TWITCH_ID};
    return getJSON('https://api.twitch.tv/helix/users', h).then(function(u){
      var me = u.data[0];
      return getJSON('https://api.twitch.tv/helix/streams/key?broadcaster_id=' + me.id, h).then(function(k){
        return {dest:'Twitch', name:'@' + me.login, url:'rtmp://ingest.global-contribute.live-video.net/app/' + k.data[0].stream_key,
          twitch:{token:t.access_token, refresh:t.refresh_token, id:me.id, login:me.login}};
      });
    });
  }

  // Uses the channel's stream key from YouTube Studio, the same key a user would paste by hand, so
  // the in-game shortcut can go live without a page creating a broadcast first.
  function youtubeAccount(t){
    var h = {'Authorization':'Bearer ' + t.access_token}, api = 'https://www.googleapis.com/youtube/v3/', name;
    return getJSON(api + 'channels?part=snippet&mine=true', h).then(function(c){
      if(!c.items || !c.items[0]) return fail('no_channel');
      name = c.items[0].snippet.title;
      return getJSON(api + 'liveStreams?part=snippet,cdn&mine=true&maxResults=50', h);
    }).then(function(s){
      var rtmp = (s.items || []).filter(function(x){ return x.cdn.ingestionType === 'rtmp'; });
      var pick = rtmp.filter(function(x){ return x.snippet.title === 'Default stream key'; })[0] || rtmp[0];
      if(!pick) return fail('no_key');
      var ing = pick.cdn.ingestionInfo;
      return {dest:'YouTube', name:name, url:ing.ingestionAddress + '/' + ing.streamName, youtube:{name:name}};
    });
  }

  // Starts a sign-in. show(code, url) is called once the code is ready; the promise resolves to
  // {dest, name, url, twitch|youtube} when the user approves. cancel() stops polling.
  function signIn(service, show){
    var s = SERVICES[service], stopped = false, timer = null;
    var p = postForm(s.device, s.params).then(function(d){
      if(!d.device_code) return fail('device');
      show(d.user_code, d.verification_uri || d.verification_url);
      var wait = (d.interval || 5) * 1000, until = Date.now() + (d.expires_in || 600) * 1000;
      var params = {client_id:s.params.client_id, device_code:d.device_code, grant_type:GRANT};
      if(s.params.scopes) params.scopes = s.params.scopes;
      if(s.secret) params.client_secret = s.secret;
      return new Promise(function(resolve, reject){
        function tick(){
          if(stopped) return reject(new Error('cancelled'));
          if(Date.now() > until) return reject(new Error('expired'));
          postForm(s.token, params).then(function(t){
            if(t.access_token) return resolve(t);
            var e = t.error || t.message;
            if(e === 'slow_down') wait += 5000;
            if(e === 'authorization_pending' || e === 'slow_down') timer = setTimeout(tick, wait);
            else reject(new Error(e === 'invalid device code' ? 'expired' : e || 'denied'));
          }, reject);
        }
        timer = setTimeout(tick, wait);
      });
    }).then(service === 'Twitch' ? twitchAccount : youtubeAccount);
    p.cancel = function(){ stopped = true; clearTimeout(timer); };
    return p;
  }

  // Saves a signed-in account's stream address and settings on the console.
  function apply(settings, account){
    return fetch('/rtmp/config?url=' + encodeURIComponent(account.url), {method:'POST'}).then(function(r){ return r.json(); }).then(function(j){
      if(!j.ok) return fail('rtmp');
      settings.dest = account.dest;
      delete settings.twitch; delete settings.youtube;
      if(account.twitch) settings.twitch = account.twitch;
      if(account.youtube) settings.youtube = account.youtube;
      return save(settings);
    });
  }

  function save(settings){ return fetch('/oc/settings?data=' + encodeURIComponent(JSON.stringify(settings)), {method:'POST'}); }

  // Calls the Twitch API for the signed-in account, refreshing its token once when it has expired.
  // Resolves to the response JSON, or null when the call fails.
  function helix(settings, method, path, body, retried){
    var a = settings.twitch;
    var h = {'Authorization':'Bearer ' + a.token, 'Client-Id':TWITCH_ID}; if(body) h['Content-Type'] = 'application/json';
    return fetch('https://api.twitch.tv/helix/' + path, {method:method, headers:h, body: body ? JSON.stringify(body) : undefined}).then(function(r){
      if(r.status === 401 && !retried && a.refresh){
        return postForm(SERVICES.Twitch.token, {client_id:TWITCH_ID, grant_type:'refresh_token', refresh_token:a.refresh}).then(function(t){
          if(!t.access_token) return null;
          a.token = t.access_token; a.refresh = t.refresh_token;
          return save(settings).then(function(){ return helix(settings, method, path, body, true); });
        });
      }
      return r.status === 204 ? {} : r.ok ? r.json() : null;
    }).catch(function(){ return null; });
  }

  function message(err){ return MESSAGES[err && err.message] || 'Couldn\'t sign in. Try again.'; }

  return {signIn:signIn, apply:apply, helix:helix, message:message};
})();
