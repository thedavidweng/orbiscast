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
    no_twitch_key:'Couldn\'t read your Twitch stream key. Try again.',
    account:'Couldn\'t read your account details. Try again.',
    rtmp:'The console rejected that stream address. Try again.',
    settings:'Couldn\'t save settings on the console. Try again.',
    liveStreamingNotEnabled:'Live streaming isn\'t turned on for this channel. Turn it on at youtube.com/features, then sign in again.'
  };

  function form(o){ return Object.keys(o).map(function(k){ return encodeURIComponent(k) + '=' + encodeURIComponent(o[k]); }).join('&'); }
  function postForm(url, o){
    return fetch(url, {method:'POST', headers:{'Content-Type':'application/x-www-form-urlencoded'}, body:form(o)})
      .then(function(r){ return r.json().catch(function(){ return {}; }); });
  }
  function getJSON(url, headers){
    return fetch(url, {headers:headers}).then(function(r){
      return r.json().catch(function(){ return {}; }).then(function(j){
        if(r.ok) return j;
        var reason = j && j.error && j.error.errors && j.error.errors[0] && j.error.errors[0].reason;
        throw new Error(reason || 'http_' + r.status);
      });
    });
  }
  function fail(code){ return Promise.reject(new Error(code)); }

  function twitchAccount(t){
    var h = {'Authorization':'Bearer ' + t.access_token, 'Client-Id':TWITCH_ID};
    return getJSON('https://api.twitch.tv/helix/users', h).then(function(u){
      var me = u && Array.isArray(u.data) && u.data[0];
      if(!me || !me.id || !me.login) return fail('account');
      return getJSON('https://api.twitch.tv/helix/streams/key?broadcaster_id=' + encodeURIComponent(me.id), h).then(function(k){
        var item = k && Array.isArray(k.data) && k.data[0];
        if(!item || !item.stream_key) return fail('no_twitch_key');
        return {dest:'Twitch', name:'@' + me.login, url:'rtmp://ingest.global-contribute.live-video.net/app/' + item.stream_key,
          twitch:{token:t.access_token, refresh:t.refresh_token || '', id:me.id, login:me.login}};
      });
    });
  }

  // Uses the channel's stream key from YouTube Studio, the same key a user would paste by hand, so
  // the in-game shortcut can go live without a page creating a broadcast first.
  function youtubeAccount(t){
    var h = {'Authorization':'Bearer ' + t.access_token}, api = 'https://www.googleapis.com/youtube/v3/', name;
    return getJSON(api + 'channels?part=snippet&mine=true', h).then(function(c){
      var ch = c && Array.isArray(c.items) && c.items[0];
      if(!ch || !ch.snippet || !ch.snippet.title) return fail('no_channel');
      name = ch.snippet.title;
      return getJSON(api + 'liveStreams?part=snippet,cdn&mine=true&maxResults=50', h);
    }).then(function(s){
      var list = s && Array.isArray(s.items) ? s.items : [];
      var rtmp = list.filter(function(x){
        return x && x.cdn && x.cdn.ingestionType === 'rtmp' && x.cdn.ingestionInfo &&
               x.cdn.ingestionInfo.ingestionAddress && x.cdn.ingestionInfo.streamName;
      });
      var pick = rtmp.filter(function(x){ return x.snippet && x.snippet.title === 'Default stream key'; })[0] || rtmp[0];
      if(!pick) return fail('no_key');
      var ing = pick.cdn.ingestionInfo;
      return {dest:'YouTube', name:name, url:ing.ingestionAddress + '/' + ing.streamName, youtube:{name:name}};
    });
  }

  // Starts a sign-in. show(code, url) is called once the code is ready; the promise resolves to
  // {dest, name, url, twitch|youtube} when the user approves. cancel() stops polling.
  function signIn(service, show){
    var s = SERVICES[service], stopped = false, timer = null;
    if(!s) return fail('device');
    var p = postForm(s.device, s.params).then(function(d){
      var verifyUrl = d && (d.verification_uri || d.verification_url);
      if(!d || !d.device_code || !d.user_code || !verifyUrl) return fail('device');
      show(d.user_code, verifyUrl);
      var wait = (d.interval || 5) * 1000, until = Date.now() + (d.expires_in || 600) * 1000;
      var params = {client_id:s.params.client_id, device_code:d.device_code, grant_type:GRANT};
      if(s.params.scopes) params.scopes = s.params.scopes;
      if(s.secret) params.client_secret = s.secret;
      return new Promise(function(resolve, reject){
        function tick(){
          if(stopped) return reject(new Error('cancelled'));
          if(Date.now() > until) return reject(new Error('expired'));
          postForm(s.token, params).then(function(t){
            if(t && t.access_token) return resolve(t);
            var e = t && (t.error || t.message);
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

  function save(settings){
    return fetch('/oc/settings', {method:'POST', headers:{'Content-Type':'application/json'}, body:JSON.stringify(settings)})
      .then(function(r){ return r.json().catch(function(){ return {ok:false}; }).then(function(j){ if(!r.ok || !j || !j.ok) return fail('settings'); return j; }); });
  }

  // Resolves to 'ok', 'failed', or 'old' when the daemon predates the request. After an update the
  // previous daemon keeps running until the console restarts, while these pages are already new.
  function daemon(path, body){
    return fetch(path, {method:'POST', headers:{'Content-Type':'text/plain'}, body:body || ''})
      .then(function(r){ return r.text(); })
      .then(function(t){
        if(t === 'Unavailable route') return 'old';
        try { return JSON.parse(t).ok ? 'ok' : 'failed'; } catch(e) { return 'failed'; }
      });
  }

  // Applies edit() to the settings stored on the console, which another page may have changed, and
  // then brings the caller's copy up to date.
  function update(settings, edit){
    return fetch('/oc/settings', {cache:'no-store'}).then(function(r){ return r.ok ? r.json() : null; }).catch(function(){ return null; }).then(function(next){
      if(!next || typeof next !== 'object') return fail('settings');
      edit(next);
      return save(next).then(function(j){
        ['dest', 'twitch', 'youtube'].forEach(function(k){ if(next[k]) settings[k] = next[k]; else delete settings[k]; });
        return j;
      });
    });
  }

  // Runs account changes one at a time, so the daemon and the settings end on the same service.
  var last = Promise.resolve();
  function queued(change){
    return function(settings, arg){
      var p = last.then(function(){ return change(settings, arg); });
      last = p.catch(function(){});
      return p;
    };
  }

  // Streams to the previous account again when the settings that name the new one weren't stored.
  function restore(settings, name){
    return function(err){
      var prev = settings.dest;
      if(prev === name || !active(settings)) return Promise.reject(err);
      return daemon('/rtmp/account?select=' + prev).catch(function(){}).then(function(){ return Promise.reject(err); });
    };
  }

  // The signed-in account being streamed to, or null when the destination uses a pasted key.
  function active(settings){
    var d = settings && settings.dest;
    return (d === 'Twitch' && settings.twitch) || (d === 'YouTube' && settings.youtube) || null;
  }

  // Saves a signed-in account's stream address and settings on the console, and streams to it.
  // The other service stays signed in.
  function apply(settings, account){
    return daemon('/rtmp/account?save=' + account.dest, account.url).then(function(r){
      return r === 'old' ? daemon('/rtmp/config', account.url) : r;
    }).then(function(r){
      if(r !== 'ok') return fail('rtmp');
      return update(settings, function(s){
        s.dest = account.dest;
        if(account.twitch) s.twitch = account.twitch;
        if(account.youtube) s.youtube = account.youtube;
      }).catch(restore(settings, account.dest));
    });
  }

  // Streams to an account that is already signed in.
  function select(settings, name){
    return daemon('/rtmp/account?select=' + name).then(function(r){
      if(r !== 'ok') return fail('select');
      return update(settings, function(s){ s.dest = name; }).catch(restore(settings, name));
    });
  }

  function signOut(settings, name){
    return daemon('/rtmp/account?forget=' + name).then(function(r){
      if(r === 'failed') return fail('settings');
      return update(settings, function(s){ delete s[name.toLowerCase()]; });
    });
  }

  // Records a destination whose key was pasted. A pasted Twitch or YouTube key replaces that sign-in.
  function useKey(settings, name){
    var out = settings[name.toLowerCase()] ? signOut(settings, name) : Promise.resolve();
    return out.then(function(){ return update(settings, function(s){ s.dest = name; }); });
  }

  // Calls the Twitch API for the signed-in account, refreshing its token once when it has expired.
  // Re-reads /oc/settings before persisting a refreshed token so another surface's edits are kept.
  // Resolves to the response JSON, or null when the call fails.
  function helix(settings, method, path, body, retried){
    var a = settings && settings.twitch;
    if(!a || !a.token) return Promise.resolve(null);
    var h = {'Authorization':'Bearer ' + a.token, 'Client-Id':TWITCH_ID}; if(body) h['Content-Type'] = 'application/json';
    return fetch('https://api.twitch.tv/helix/' + path, {method:method, headers:h, body: body ? JSON.stringify(body) : undefined}).then(function(r){
      if(r.status === 401 && !retried && a.refresh){
        return postForm(SERVICES.Twitch.token, {client_id:TWITCH_ID, grant_type:'refresh_token', refresh_token:a.refresh}).then(function(t){
          if(!t || !t.access_token) return null;
          a.token = t.access_token;
          if(t.refresh_token) a.refresh = t.refresh_token;
          return fetch('/oc/settings', {cache:'no-store'})
            .then(function(sr){ return sr.ok ? sr.json().catch(function(){ return null; }) : null; }, function(){ return null; })
            .then(function(latest){
              if(latest && typeof latest === 'object' && latest.twitch && latest.twitch.id === a.id){
                latest.twitch.token = a.token;
                latest.twitch.refresh = a.refresh;
                return save(latest).catch(function(){});
              }
            })
            .then(function(){ return helix(settings, method, path, body, true); });
        });
      }
      return r.status === 204 ? {} : r.ok ? r.json().catch(function(){ return null; }) : null;
    }).catch(function(){ return null; });
  }

  function message(err){ return MESSAGES[err && err.message] || 'Couldn\'t sign in. Try again.'; }

  return {signIn:signIn, active:active, apply:queued(apply), select:queued(select), signOut:queued(signOut), useKey:queued(useKey), helix:helix, message:message};
})();
