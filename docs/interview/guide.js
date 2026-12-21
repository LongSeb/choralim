// SPDX-License-Identifier: Apache-2.0
(() => {
  "use strict";
  const id = key => document.getElementById(key);
  const pages = [...document.querySelectorAll("main article")];
  const nav = id("rail"), search = id("find"), dialog = id("lightbox");
  const film = id("film");
  const movie = film.querySelector("video");
  id("watch").onclick = () => {
    audio.pause();
    film.showModal();
    movie.currentTime = 0;
    movie.play().catch(()=>{ /* Native controls remain available. */ });
  };
  film.onclose = () => movie.pause();
  const audio = document.querySelector("audio");
  const pad = n => String(n).padStart(2, "0");
  const headings = [];
  const links = pages.map((page,i) => {
    const group = page.querySelector(".folio span").textContent;
    if (!headings.length || headings.at(-1).textContent !== group) {
      const h = document.createElement("h3");
      h.textContent = group;
      id("topics").append(h);
      headings.push(h);
    }
    const a = document.createElement("a");
    a.href = "#" + page.id;
    a.innerHTML = "<em>" + pad(i+1) + "</em>" + page.dataset.topic;
    id("topics").append(a);
    return a;
  });
  function expand(open) {
    nav.classList.toggle("open",open);
    id("menu").setAttribute("aria-expanded",String(open));
  }
  id("menu").onclick = () => expand(!nav.classList.contains("open"));
  function filter() {
    const term = search.value.trim().toLowerCase();
    headings.forEach(h => h.hidden = !!term);
    links.forEach((a,i) => {
      a.style.display = (a.textContent+" "+pages[i].textContent).toLowerCase().includes(term) ? "" : "none";
    });
  }
  search.oninput = filter;
  search.onkeydown = e => {
    if (e.key === "Enter") links.find(a => !a.style.display)?.click();
  };
  let current;
  function show() {
    if (film.open) film.close();
    if (dialog.open) dialog.close();
    current = Math.max(0,pages.findIndex(p => p.id === location.hash.slice(1)));
    if (pages[current].id !== "demo") audio.pause();
    pages.forEach((page,i) => {
      page.classList.toggle("active",i===current);
      if (i===current) links[i].setAttribute("aria-current","page");
      else links[i].removeAttribute("aria-current");
    });
    id("count").textContent = pad(current+1)+" / "+pages.length;
    id("prev").disabled = current===0;
    id("next").disabled = current===pages.length-1;
    search.value = "";
    filter();
    expand(false);
    const a = links[current];
    if (a.offsetTop-nav.scrollTop < 64 || a.offsetTop-nav.scrollTop > nav.clientHeight-36)
      nav.scrollTop = a.offsetTop-nav.clientHeight/2;
    window.scrollTo(0,0);
  }
  function step(delta) {
    if (pages[current+delta]) location.hash = pages[current+delta].id;
  }
  id("prev").onclick = () => step(-1);
  id("next").onclick = () => step(1);
  window.addEventListener("hashchange",show);
  document.addEventListener("click",e=>{
    const a=e.target.closest('a[href^="#"]');
    if (a && a.hash === location.hash) {e.preventDefault();show();}
  });
  document.addEventListener("keydown",e => {
    if (dialog.open || film.open || e.metaKey || e.ctrlKey || e.altKey) return;
    if (e.key==="Escape") { search.value="";filter();expand(false);search.blur();return; }
    if (e.target.closest("input,select,audio,textarea")) return;
    if (e.key==="/") {e.preventDefault();expand(true);search.focus();return;}
    if (e.key==="ArrowLeft" || e.key==="ArrowRight") {e.preventDefault();step(e.key==="ArrowLeft"?-1:1);}
  });
  document.querySelectorAll(".zoom").forEach(button => button.onclick = () => {
    const img = button.querySelector("img");
    dialog.querySelector("img").src = img.src;
    dialog.querySelector("img").alt = img.alt;
    dialog.querySelector("p").textContent = img.alt;
    dialog.showModal();
  });
  dialog.onclick = e => {if (e.target===dialog || e.target.tagName==="IMG") dialog.close();};
  const root = document.documentElement;
  id("theme").onclick = () => {
    const purple = root.dataset.theme !== "royal-purple";
    root.dataset.theme = purple ? "royal-purple" : "obsidian-amber";
    id("theme").textContent = purple ? "Obsidian" : "Royal Purple";
  };
  id("print").onclick = () => window.print();
  function latency() {
    const frames = +id("frames").value, rate = +id("rate").value;
    id("budget").textContent = (1000*frames/rate).toFixed(2)+" ms";
    id("formula").textContent = frames+" ÷ "+rate.toLocaleString("en-US")+" × 1,000";
  }
  id("frames").onchange = id("rate").onchange = latency;
  // Attack time in seconds, string and fret, from the credited project demo.
  const riff = [[.208,4,7],[.448,3,7],[.704,2,5],[1.120,1,5],[1.504,2,5],[2.560,3,7],[2.768,2,6],[2.976,2,7],[3.216,3,7]];
  let notes=[];
  function drawTab() {
    id("staff").replaceChildren();
    [..."eBGDAE"].forEach((label,i)=>{
      const line=document.createElement("div");
      line.className="course";
      line.innerHTML="<span>"+label+"</span>";
      riff.forEach(([time,string,fret],j)=>{
        if (string!==i+1) return;
        const dot=document.createElement("b");
        dot.style.left = (100*time/3.77)+"%";
        dot.textContent = fret;
        if (j===7) dot.className="selected";
        notes[j]=dot;
        line.append(dot);
      });
      id("staff").append(line);
    });
    document.querySelectorAll("[data-voice]").forEach(b=>b.setAttribute("aria-pressed",String(Number(b.dataset.voice)===riff[7][1])));
  }
  drawTab();
  document.querySelectorAll("[data-voice]").forEach(b=>b.onclick=()=>{
    riff[7]=b.dataset.voice==="2"?[2.976,2,7]:[2.976,3,11];
    drawTab();
  });
  function follow() {
    const t=audio.currentTime;
    id("clock").textContent=t.toFixed(2)+" / 3.77 s";
    notes.forEach((n,i)=>n.classList.toggle("sound",!audio.ended && t>=riff[i][0] && t<(riff[i+1]?.[0]??3.77)));
  }
  let timer;
  audio.onplaying=()=>{clearInterval(timer);timer=setInterval(follow,35);};
  audio.onpause=()=>{clearInterval(timer);follow();};
  audio.onseeked=audio.onended=follow;
  const checks=[...document.querySelectorAll(".tests input")];
  const key="choralim-1ef9f15-tests";
  function refresh(save) {
    const done=checks.filter(box=>box.checked).map(box=>box.id);
    let status="Session only";
    try {
      if (save) localStorage.setItem(key,JSON.stringify(done));
      if (localStorage.getItem(key)) status="Saved locally";
    } catch {}
    document.querySelectorAll(".progress output").forEach(o=>o.textContent=done.length+" of "+checks.length+" checked · "+status);
  }
  let saved=[];
  try { saved=JSON.parse(localStorage.getItem(key)||"[]"); } catch {}
  checks.forEach(box=>{
    box.checked=Array.isArray(saved) && saved.includes(box.id);
    box.onchange=()=>refresh(true);
  });
  refresh(false);
  document.querySelectorAll(".report").forEach(b=>b.onclick=()=>{
    const lines=["# Choralim preview 1ef9f15","","OS / DAW / interface / sample rate / buffer","",""];
    for(const box of checks) lines.push("- ["+(box.checked?"x":" ")+"] "+box.parentNode.innerText.trim(),"  - Observed result and reproduction steps","","");
    const a=document.createElement("a");
    a.href=URL.createObjectURL(new Blob([lines.join("\n")],{type:"text/plain"}));
    a.download="Choralim-test-notes.md";
    a.click();
    setTimeout(()=>URL.revokeObjectURL(a.href),10000);
  });
  root.classList.add("js");
  show();
})();
