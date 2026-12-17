// SPDX-License-Identifier: GPL-3.0-only
using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace PearMusic;

// Ephemeral remote. No filesystem server, cookies, proxying, or audio transfer.
// The invite is a fragment. Only the page's same-origin API requests carry it.
internal sealed class ListeningRoom : IDisposable
{
    private readonly HttpListener listener = new();
    private readonly string key = Convert.ToHexString(RandomNumberGenerator.GetBytes(32));
    private readonly Func<ListeningRoom, string, string, Task<string?>> action;
    private readonly SemaphoreSlim requests = new(8);
    private readonly string origin;
    private readonly long expires;
    public string Invite => origin + "/#" + key;
    public bool Active => listener.IsListening && Environment.TickCount64 < expires;

    internal static bool Private(IPAddress ip) => ip.GetAddressBytes() is
        [127, 0, 0, 1] or [10, _, _, _] or [172, >= 16 and <= 31, _, _] or [192, 168, _, _];

    public static IEnumerable<IPAddress> Addresses()
    {
        yield return IPAddress.Loopback;
        foreach (var ip in NetworkInterface.GetAllNetworkInterfaces()
            .Where(n => n.OperationalStatus == OperationalStatus.Up && n.NetworkInterfaceType != NetworkInterfaceType.Loopback)
            .SelectMany(n => n.GetIPProperties().UnicastAddresses).Select(a => a.Address).Where(Private).Distinct())
            yield return ip;
    }

    internal ListeningRoom(IPAddress address, Func<ListeningRoom, string, string, Task<string?>> action)
    {
        if (!Private(address)) throw new ArgumentException("Choose a private network.");
        this.action = action;
        using var probe = new TcpListener(address, 0);
        probe.Start();
        origin = $"http://{address}:{((IPEndPoint)probe.LocalEndpoint).Port}";
        probe.Stop();
        expires = Environment.TickCount64 + 2 * 60 * 60 * 1000;
        listener.Prefixes.Add(origin + "/");
        try { listener.Start(); }
        catch { listener.Close(); throw; }
        _ = Task.Run(Serve);
    }

    private async Task Serve()
    {
        try
        {
            while (Active)
            {
                var context = await listener.GetContextAsync();
                if (!requests.Wait(0)) { context.Response.Abort(); continue; }
                _ = Respond(context);
            }
        }
        catch (Exception) { listener.Close(); }
    }

    private async Task Respond(HttpListenerContext context)
    {
        var q = context.Request;
        var r = context.Response;
        try
        {
            r.KeepAlive = false;
            r.StatusCode = 403;
            r.Headers["Cache-Control"] = "no-store";
            r.Headers["Referrer-Policy"] = "no-referrer";
            r.Headers["Content-Security-Policy"] = "default-src 'none'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'; connect-src 'self'; img-src data:; style-src 'unsafe-inline'; script-src 'unsafe-inline'";
            if (!Active || !Private(q.RemoteEndPoint.Address) ||
                "http://" + q.Headers["Host"] != origin || (q.Headers["Origin"] is { } source && source != origin) ||
                q.Headers["Sec-Fetch-Site"] == "cross-site" && q.RawUrl != "/") return;
            bool page = q.HttpMethod == "GET" && q.RawUrl == "/";
            string? text;
            if (page) text = Page;
            else
            {
                var secret = q.Headers["X-Pear-Key"];
                if (secret?.Length != key.Length || !CryptographicOperations.FixedTimeEquals(
                    Encoding.UTF8.GetBytes(key), Encoding.UTF8.GetBytes(secret))) return;
                string command = (q.RawUrl ?? "").TrimStart('/');
                if (command is "state" or "queue" or "cover" ? q.HttpMethod != "GET" :
                    q.HttpMethod != "POST" || command is not ("suggest" or "toggle" or "next" or "previous"
                        or "play-queued" or "up" or "down" or "remove" or "seek" or "volume")) return;
                string id = "";
                if (command == "suggest")
                {
                    string input = q.Headers["X-Pear-Song"] ?? "";
                    if (input.Length is > 0 and <= 20 && input[0] != '0' && input.All(char.IsAsciiDigit)) id = input;
                    else if (input.Length > 1024 || CatalogLink.Parse(input, out id) != CatalogTarget.Song)
                    { r.StatusCode = 400; return; }
                }
                else if (command is "play-queued" or "up" or "down" or "remove" or "seek" or "volume")
                {
                    id = q.Headers["X-Pear-Value"] ?? "";
                    if (!RemoteInput.Parse(command, id, out _)) { r.StatusCode = 400; return; }
                }
                text = await action(this, command, id);
                if (text == null) return;
            }
            var data = Encoding.UTF8.GetBytes(text);
            r.StatusCode = 200;
            r.ContentType = (page ? "text/html" : "application/json") + "; charset=utf-8";
            r.ContentLength64 = data.Length;
            using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(4));
            await r.OutputStream.WriteAsync(data, timeout.Token);
        }
        catch (Exception) { r.Abort(); }
        finally { requests.Release(); try { r.Close(); } catch (Exception) { } }
    }

    internal static string State(string title, string artist, bool playing, bool controls, double seconds,
        IEnumerable<string> suggestions, string song = "", object? remote = null) => JsonSerializer.Serialize(new
        { title, artist, playing, controls, song, position = double.IsFinite(seconds) ? Math.Max(0, seconds) : 0,
          seconds = double.IsFinite(seconds) ? (int)Math.Max(0, seconds) : 0, suggestions, remote });

    public void Dispose() => listener.Close();

    private const string Page = """
        <!doctype html><html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
        <title>Pear Music · Listening room</title>
        <style>
        *{box-sizing:border-box}[hidden]{display:none!important}
        body{background:linear-gradient(#2b1a2a,#101014 28rem) no-repeat #101014;color:#fff6fc;font:1rem system-ui;margin:0 auto;max-width:35rem;padding:1rem;overflow-wrap:anywhere}
        header,.row,.inline{display:flex;align-items:center;gap:.55rem}
        header{justify-content:space-between;padding:1rem 0 1.75rem;color:#ffbfdb;font-weight:600}
        .badge,h2{letter-spacing:.12em;text-transform:uppercase;font-size:.73rem}
        main{text-align:center}h1{font-size:clamp(1.6rem,6vw,2rem);line-height:1.1;letter-spacing:-.04em;margin:1rem 0 .4rem}
        #art{margin:auto;display:grid;place-items:center;position:relative;overflow:hidden;width:min(56vw,30vh,16rem);aspect-ratio:1;border-radius:1.25rem;
          background:repeating-radial-gradient(circle,#3b2344 0 3px,#44294b 4px 5px);box-shadow:0 12px 28px #0004}
        #art span{display:grid;place-items:center;width:44%;aspect-ratio:1;border-radius:50%;color:#291923;background:#ffbad9;font:bold 2rem system-ui}
        img{position:absolute;width:100%;height:100%}
        p,small,#clock{color:#c9bfd2;margin:.35rem 0 .9rem}#clock{font-size:.85rem;font-variant-numeric:tabular-nums}
        #lyric{font-size:1.12rem;color:#ffbfdb;margin:1rem 0;line-height:1.35}
        section{background:#201d27;padding:1rem;border-radius:1rem;margin-bottom:1rem}
        h2{margin:0 0 .7rem;color:#ffbfdb}
        button,input{padding:.72rem;border:0;border-radius:.8rem;font:inherit;min-height:44px}
        input{width:100%;min-width:0;background:#100f14;color:white;accent-color:#ffaecd}
        button{background:#3c3446;color:white;cursor:pointer;touch-action:manipulation}
        button:disabled{opacity:.36;cursor:default}button:active{background:#654866}
        button.primary{color:#291923;background:#ffbad9;font-weight:600}
        #controls{display:flex;justify-content:center;gap:.6rem;margin:.75rem 0}
        #controls button{border-radius:3rem;width:30%;padding:.88rem 0}
        input[type=range]{padding:0;margin:0;background:none}
        .inline{font-size:.9rem;color:#ded4e4;white-space:nowrap}.inline input{flex:1;width:0}.inline button{flex-shrink:0}#level{min-width:3rem;text-align:right}
        #notice{display:block;text-align:center;margin:.4rem 0;color:#ffbfdb;min-height:1.4rem}
        .row{gap:.25rem;border-bottom:1px solid #39323f;padding:.55rem 0}
        .row:last-child{border:none}.row button{width:44px;flex-shrink:0;padding:0;font-size:1.25rem}
        .row .track{flex:1;min-width:0;display:grid;text-align:left;font-size:.95rem;background:none;padding:0}
        .track small{margin:.2rem 0 0}.track b,.track small{white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
        #pending{margin:.75rem 0 0;font-size:.85rem}footer{font-size:.85rem;color:#ada4b8;text-align:center}
        input[type=search],#song{font-size:1rem}#more{width:100%}
        @media(max-width:370px){.row{display:grid;grid-template-columns:1fr repeat(3,44px)}.row .track{grid-row:1;grid-column:1/-1}}
        </style>
        <header>Pear Music <span class="badge">Listening room</span></header>
        <main>
          <div id="art"><span>♫</span><img hidden id="cover" alt=""></div>
          <h1 id="title">Connecting…</h1><p id="artist"></p>
          <div id="lyric" hidden></div>
          <input id="seek" hidden type="range" aria-label="Seek in song" min="0">
          <div id="clock"></div>
          <div id="controls" hidden><button id="previous">Previous</button><button class="primary" id="toggle">Play</button><button id="next">Next</button></div>
          <label id="sound" class="inline" hidden>Volume <input id="volume" type="range" min="0" max="100"><span id="level"></span></label>
        </main>
        <output id="notice"></output>
        <section id="queue" hidden><h2 id="count">Up next</h2>
          <input id="filter" type="search" aria-label="Search queue" placeholder="Find a song in the queue">
          <div id="entries"></div><button id="more" hidden>Show more</button>
        </section>
        <section><h2><label for="song">Request a song</label></h2>
          <div class="inline"><input id="song" placeholder="Apple Music link or ID" autocomplete="off" maxlength="1024"><button class="primary" id="send">Send</button></div>
          <p id="pending"></p></section>
        <footer>Audio plays on the host. The host approves requests.</footer>
        <script>
        const key=location.hash.slice(1), el=id=>document.getElementById(id);
        history.replaceState(null,'','/');
        let state, stopped=false, serial=0, queue, limit=25, cover='', dragging='', seekId='';
        const clock=s=>Math.floor(s/60)+':'+String(s%60).padStart(2,'0');
        function request(cmd,value){
          const headers={'X-Pear-Key':key};
          if(cmd==='suggest')headers['X-Pear-Song']=encodeURI(el('song').value.trim());
          if(value!=null)headers['X-Pear-Value']=String(value);
          return fetch('/'+cmd,{method:['state','cover','queue'].includes(cmd)?'GET':'POST',headers,credentials:'omit',redirect:'error'});
        }
        function renderQueue(){
          const list=el('entries');
          list.replaceChildren();
          el('queue').hidden=!queue;
          if(!queue)return;
          const {songs,version}=queue, filter=el('filter').value.toLowerCase().trim();
          el('count').textContent='Up next · '+songs.length;
          el('filter').hidden=!songs.length;
          let found=0;
          songs.forEach(({title,artist},i)=>{
            if(!(title+' '+artist).toLowerCase().includes(filter))return;
            if(++found>limit)return;
            const row=document.createElement('div');
            row.className='row';
            function button(cmd,label,hint,disabled=false){
              const b=document.createElement('button');
              b.textContent=label;b.title=hint+' · '+title;b.setAttribute('aria-label',b.title);
              b.onclick=()=>call(cmd,version+':'+i);b.disabled=disabled;
              row.append(b);
            }
            if(state.remote?.edit)button('play-queued','▶','Play now');
            const track=document.createElement('div'), name=document.createElement('b'), by=document.createElement('small');
            track.className='track';name.textContent=(i+1)+'. '+title;by.textContent=artist;
            track.append(name,by);row.append(track);
            if(state.remote?.edit){
              button('up','↑','Move up',i===0);button('down','↓','Move down',i===songs.length-1);
              button('remove','×','Remove from queue');
            }
            list.append(row);
          });
          el('more').hidden=found<=limit;
          if(!found)list.textContent=songs.length?'No matches.':'Queue is empty.';
        }
        async function content(cmd,version){
          const r=await request(cmd);
          if(!r.ok)return;
          const data=await r.json();
          if(stopped||version!==state.remote?.[cmd]||data.version!==version)return;
          if(cmd==='queue'){queue=data;renderQueue()}
          else{cover=version;el('cover').src='data:image/png;base64,'+data.png;el('cover').hidden=false}
        }
        function show(s){
          const old=state;state=s;
          const info=s.remote||{};
          el('title').textContent=s.title||'Nothing playing';el('artist').textContent=s.artist;
          el('lyric').textContent=info.lyric||'';el('lyric').hidden=!info.lyric;
          el('controls').hidden=!s.controls;el('toggle').textContent=s.playing?'Pause':'Play';
          el('pending').textContent=s.suggestions.length?'Waiting for approval · '+s.suggestions.join(', '):'No pending requests';
          el('seek').hidden=!info.seek;el('sound').hidden=info.volume==null;
          if(dragging!=='seek'){
            el('seek').max=Math.max(0,info.duration-1);el('seek').value=s.seconds;seekId=info.seek;
            el('clock').textContent=(s.playing?'Playing':'Paused')+' · '+clock(s.seconds)+(info.duration?' / '+clock(info.duration):'');
          }
          if(dragging!=='volume'&&info.volume!=null){
            el('volume').value=info.volume;el('level').textContent=info.volume+'%';
          }
          if(!info.queue&&queue){queue=null;renderQueue()}
          if(queue&&old?.remote?.edit!==info.edit)renderQueue();
          if(info.queue&&queue?.version!==info.queue)content('queue',info.queue).catch(()=>{});
          if(cover!==(info.cover||'')){
            cover='';el('cover').hidden=true;el('cover').removeAttribute('src');
            if(info.cover)content('cover',info.cover).catch(()=>{});
          }
        }
        async function call(cmd,value){
          if(stopped)return;
          const n=++serial;
          try{
            const r=await request(cmd,value);
            if(!r.ok){
              if(cmd==='state'){disconnect();return}
              el('notice').textContent=cmd==='suggest'&&r.status===400?'Paste a valid song link or ID.':'Action unavailable. Check the room and try again.';
              return;
            }
            const s=await r.json();
            if(n===serial&&!stopped)show(s);
            if(cmd!=='state')el('notice').textContent=cmd==='suggest'?'Request sent.':'';
            if(cmd==='suggest')el('song').value='';
          }catch{if(n===serial)disconnect()}
        }
        function disconnect(){
          stopped=true;show({title:'Disconnected',artist:'',seconds:0,suggestions:[]});
          el('notice').textContent='Disconnected. Open a fresh invitation to reconnect.';
        }
        for(const cmd of ['previous','toggle','next'])el(cmd).onclick=()=>call(cmd);
        el('send').onclick=()=>call('suggest');
        el('filter').oninput=()=>{limit=25;renderQueue()};
        el('more').onclick=()=>{limit+=25;renderQueue()};
        for(const cmd of ['volume','seek']){
          const slider=el(cmd);
          slider.oninput=()=>{
            dragging=cmd;
            if(cmd==='seek')el('clock').textContent=clock(+slider.value)+' / '+clock(state.remote.duration);
            else el('level').textContent=slider.value+'%';
          };
          slider.onchange=()=>{
            dragging='';
            return call(cmd,cmd==='volume'?slider.value:seekId+':'+slider.value);
          };
          slider.onpointercancel=()=>{dragging=''};
        }
        async function refresh(){await call('state');if(!stopped)setTimeout(refresh,state?.playing?900:2200)}
        if(/^[0-9A-F]{64}$/.test(key))refresh();else el('title').textContent='Use your room invitation';
        </script></html>
        """;
}
