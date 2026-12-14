/* SHA-256 fallback also works on a local HTTP origin without WebCrypto. */
function sha256Bytes(bytes) {
  const k = [0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2];
  const size = Math.ceil((bytes.length + 9) / 64) * 64;
  const data = new Uint8Array(size); data.set(bytes); data[bytes.length] = 128;
  const view = new DataView(data.buffer), bits = bytes.length * 8;
  view.setUint32(size - 8, Math.floor(bits / 0x100000000)); view.setUint32(size - 4, bits >>> 0);
  const h = new Uint32Array([0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19]);
  const w = new Uint32Array(64), r = (v,n) => (v >>> n) | (v << (32-n));
  for (let at = 0; at < size; at += 64) {
    for (let i=0; i<16; i++) w[i] = view.getUint32(at+i*4);
    for (let i=16; i<64; i++) {
      const a=w[i-15], b=w[i-2];
      w[i]=(w[i-16]+(r(a,7)^r(a,18)^(a>>>3))+w[i-7]+(r(b,17)^r(b,19)^(b>>>10)))>>>0;
    }
    let [a,b,c,d,e,f,g,v] = h;
    for (let i=0; i<64; i++) {
      const t1=(v+(r(e,6)^r(e,11)^r(e,25))+((e&f)^(~e&g))+k[i]+w[i])>>>0;
      const t2=((r(a,2)^r(a,13)^r(a,22))+((a&b)^(a&c)^(b&c)))>>>0;
      v=g;g=f;f=e;e=(d+t1)>>>0;d=c;c=b;b=a;a=(t1+t2)>>>0;
    }
    const out=[a,b,c,d,e,f,g,v]; for (let i=0;i<8;i++) h[i]=(h[i]+out[i])>>>0;
  }
  return Array.from(h, v=>v.toString(16).padStart(8,'0')).join('');
}
const boardMarker = 'WS35-OTA-V1:ESP32-S3-Touch-LCD-3.5-C:slots=0,2';
function imageInfo(data) {
  if (data.length < 288 || data.length > 0x400000) throw Error('ファイルのサイズが対応範囲外です。');
  const v = new DataView(data.buffer, data.byteOffset, data.byteLength);
  const text = (at,n) => new TextDecoder().decode(data.slice(at,at+n)).split('\0')[0];
  if (data[0]!==0xe9 || data[1]<1 || data[1]>16 || v.getUint16(12,true)!==9 || v.getUint32(32,true)!==0xabcd5432 || text(80,32)!=='muse-gadget') throw Error('この本体用のファームウェアではありません。');
  if (!new TextDecoder().decode(data).includes(boardMarker)) throw Error('WaveshareのOTA対応ファームウェアを選んでください。');
  return {version:text(48,32),elf_sha256:Array.from(data.slice(176,208),v=>v.toString(16).padStart(2,'0')).join('')};
}
async function otaPage() {
  const form=document.getElementById('form'), button=document.getElementById('update');
  const message=document.getElementById('message'), progress=document.getElementById('progress');
  let state=null, active=false, messageHeld=false;
  const say=(text,error=false)=>{message.textContent=text;message.className=error?'error':'';};
  const getStatus=async()=>{const r=await fetch('/api/status',{cache:'no-store'});if(!r.ok)throw Error('接続に失敗しました。');return r.json();};
  const refresh=async()=>{
    if(active)return;
    try {
      state=await getStatus();
      document.getElementById('identity').textContent=`${state.model}\nMAC: ${state.mac}\n現在のバージョン: ${state.version}`;
      document.getElementById('identity').style.whiteSpace='pre-line';
      button.disabled=!state.layout_ready || !state.token_configured || !state.healthy || state.busy || state.pending_verify;
      if(messageHeld)return;
      if(!state.layout_ready)say('初回のUSBセットアップが必要です。');
      else if(!state.token_configured)say('USBでOTAキーを設定してください。');
      else if(!state.healthy || state.pending_verify)say('起動後の動作確認中です。しばらくお待ちください。');
      else if(state.busy)say('更新処理中です。');
      else say('本体のMACとファームウェアを確認して更新できます。');
    } catch(e){button.disabled=true;say('本体へ接続できません。同じWi-Fiに接続してください。',true);}
  };
  const errors={token:'OTAキーが一致しません。',wrong_device:'対象のMACが一致しません。',wrong_firmware:'この本体用のファームウェアではありません。',wrong_board:'別機種のファームウェアです。',checksum:'転送データの照合に失敗しました。',signature_or_image:'ファームウェアの署名・内容を検証できません。同じ署名鍵で作成したファイルを使ってください。',camera_busy:'カメラを停止してから再度お試しください。',boot_check_pending:'起動後の動作確認が終わるまでお待ちください。'};
  form.addEventListener('submit',async event=>{
    event.preventDefault();
    if(active || !state)return;
    try {
      const mac=document.getElementById('mac').value.trim().toUpperCase();
      if(mac!==state.mac.toUpperCase())throw Error('更新対象のMACが一致しません。');
      const token=document.getElementById('token').value.trim();
      if(!/^[0-9a-fA-F]{64}$/.test(token))throw Error('OTAキーは64桁の16進数です。');
      const file=document.getElementById('firmware').files[0];
      if(!file)throw Error('ファームウェアを選んでください。');
      active=true;messageHeld=false;button.disabled=true;say('ファイルを確認しています…');
      const bytes=new Uint8Array(await file.arrayBuffer()), info=imageInfo(bytes), digest=sha256Bytes(bytes);
      say(`バージョン ${info.version} を転送しています…`);
      await new Promise((resolve,reject)=>{
        const xhr=new XMLHttpRequest();xhr.open('POST','/api/update');xhr.timeout=600000;
        xhr.setRequestHeader('Content-Type','application/octet-stream');xhr.setRequestHeader('X-OTA-Target',mac);
        xhr.setRequestHeader('X-OTA-Token',token);xhr.setRequestHeader('X-OTA-SHA256',digest);
        xhr.upload.onprogress=e=>{if(e.lengthComputable)progress.value=e.loaded/e.total*100;};
        xhr.onerror=()=>reject(Error('転送中に接続が切れました。'));
        xhr.ontimeout=()=>reject(Error('更新が時間切れになりました。'));
        xhr.onload=()=>{let r={};try{r=JSON.parse(xhr.responseText);}catch(e){}if(xhr.status===200 && r.ok)resolve();else reject(Error(errors[r.error]||'更新を完了できませんでした。'));};
        xhr.send(file);
      });
      say('転送完了。本体の再起動と動作確認を待っています…');
      for(let attempt=0;attempt<180;attempt++) {
        await new Promise(resolve=>setTimeout(resolve,1000));
        try {
          const next=await getStatus();
          if(next.mac.toUpperCase()!==mac)throw Error('別の本体へ接続されています。');
          if(!next.busy && next.healthy && !next.pending_verify) {
            if(next.elf_sha256!==info.elf_sha256)throw Error('更新前のファームウェアに戻りました。');
            progress.value=100;say(`更新完了：${next.version}`);messageHeld=true;active=false;state=next;button.disabled=false;document.getElementById('identity').textContent=`${next.model}\nMAC: ${next.mac}\n現在のバージョン: ${next.version}`;return;
          }
        } catch(e) {if(e.message.includes('戻りました') || e.message.includes('別の本体'))throw e;}
      }
      throw Error('再起動後の確認が時間切れになりました。本体の状態を確認してください。');
    } catch(e){say(e.message,true);messageHeld=true;active=false;button.disabled=false;}
  });
  await refresh();setInterval(refresh,3000);
}
if(typeof module!=='undefined')module.exports={sha256Bytes,imageInfo};
if(typeof document!=='undefined')otaPage();
