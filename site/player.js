// Plays the recorded run once when it comes into view; the button skips to the end or plays it
// again. The steps beside it (`data-at`: what stands in the line a step begins with) light up as it
// passes them. Without this script, or when the reader asked for less motion, the last screen stands.
(() => {
  const button = document.querySelector(".play");
  const steps = [...document.querySelectorAll("[data-at]")];
  const light = (now) => steps.forEach((step, n) => step.classList.toggle("now", n === now));
  let timer = 0;
  let stop = () => {};
  const play = (pressed) => {
    const screen = [...document.querySelectorAll(".term")].find((s) => s.offsetParent);
    if (!screen) return;
    // On a phone the button stands below the terminal: the run starts at its top.
    if (pressed && screen.getBoundingClientRect().top < 0) screen.scrollIntoView();
    const { rows, frames } = JSON.parse(screen.nextElementSibling.textContent);
    const lines = [...screen.querySelectorAll(".row")];
    const live = document.createElement("span");
    live.className = "live";
    live.setAttribute("aria-hidden", "true");
    // Measured once: the lines only hide, so nothing has to be laid out at every frame.
    const tops = [...lines.map((line) => line.offsetTop), screen.firstChild.offsetHeight];
    const starts = steps.map((step) => lines.findIndex((line) => line.textContent.includes(step.dataset.at)));
    let seen = lines.length;
    screen.firstChild.append(live);
    screen.scrollLeft = 0;
    stop = () => {
      clearTimeout(timer);
      live.remove();
      for (const line of lines) line.style.opacity = "";
      light(-1);
      button.textContent = "Play it again";
      stop = () => {};
    };
    button.textContent = "Skip to the end";
    const show = (i) => {
      if (i === frames.length) return stop();
      const [ms, shown, ...now] = frames[i];
      while (seen > shown) lines[--seen].style.opacity = 0;
      while (seen < shown) lines[seen++].style.opacity = "";
      light(Math.max(0, starts.findLastIndex((at) => at < shown)));
      live.style.transform = `translateY(${tops[shown]}px)`; // moved, not laid out again
      live.innerHTML = now.map((n) => rows[n]).join("\n");
      timer = setTimeout(show, ms, i + 1);
    };
    show(0);
  };
  button.hidden = false;
  button.addEventListener("click", () => (button.textContent === "Skip to the end" ? stop() : play(true)));
  if (matchMedia("(prefers-reduced-motion: reduce)").matches) return;
  new IntersectionObserver((seen, observer) => {
    if (!seen[0].isIntersecting) return;
    observer.disconnect();
    play();
  }, { threshold: 0.2 }).observe(button.closest("section"));
})();
