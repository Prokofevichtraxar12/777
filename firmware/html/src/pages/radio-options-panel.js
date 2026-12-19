import {html, LitElement} from 'lit'
import {customElement, state} from 'lit/decorators.js'
import {elrsState} from '../utils/state.js'
import {saveJSONWithReboot, showAlert} from '../utils/feedback.js'

const channels = [0, 6, 7, 8, 9, 10, 11, 12, 17]
const channelName = ch => ch === 0 ? 'Off' : ch === 17 ? 'Always Auto' : `CH${ch}`

function summary([ch, low, high, low2, high2, base, end]) {
    const pool = `${low}–${high}` + (low2 ? ` + ${low2}–${high2}` : '')
    return `${channelName(ch)} · Pool ${pool} MHz · Base ${base ? `${base}–${end} MHz` : 'full grid'}`
}

@customElement('radio-options-panel')
class RadioOptionsPanel extends LitElement {
    radio = elrsState.settings['zn-radio']
    @state() accessor draft = this.radio.saved ?? this.radio.defaults

    createRenderRoot() {
        return this
    }

    render() {
        const {min, max, active, saved, defaults} = this.radio
        const current = active ?? defaults
        const next = saved ?? defaults
        return html`
            <div class="mui-panel mui--text-title">Зарница 1 · AUTO_TUNE</div>
            <form class="mui-panel mui-form" @submit=${this.save}>
                <p><b>TX and RX must use the same grid and settings or the link may fail.</b>
                    Save on both modules while disarmed. Changes apply only after reboot.</p>
                <p>Fixed grid: ${min}–${max} MHz<br>
                    <b>Active:</b> ${summary(current)}
                    ${current.join() !== next.join() ? html`<br><b>After reboot:</b> ${summary(next)}` : ''}
                </p>
                <div class="mui-select">
                    <select id="zn-channel" @change=${e => this.edit(0, Number(e.target.value))}>
                        ${channels.map(ch => html`
                            <option value=${ch} .selected=${ch === this.draft[0]}>${channelName(ch)}</option>
                        `)}
                    </select>
                    <label for="zn-channel">AutoTune switch</label>
                </div>
                <p>Low: base (CUSTOM_FREQ) · Middle: Auto · High: full pool.
                    Use 0,0 to omit pool 2 or use the full grid as the base.
                    The combined pool and any custom base each need at least four sub-bands including SYNC.</p>
                ${['Pool 1', 'Pool 2', 'Base'].map((name, row) => html`
                    <div style="display:grid;grid-template-columns:1fr 1fr;gap:16px">
                        ${['min', 'max'].map((edge, col) => {
                            const index = 1 + 2 * row + col
                            return html`<div class="mui-textfield">
                                <input id="zn-${index}" type="text" inputmode="numeric" required
                                       pattern="[0-9]{1,4}" .value=${this.draft[index]}
                                       @input=${e => this.edit(index, e.target.value)}>
                                <label for="zn-${index}">${name} ${edge} (MHz)</label>
                            </div>`
                        })}
                    </div>
                `)}
                <div class="mui-textfield">
                    <input id="zn-profile" .value=${`${min}-${max}:${this.draft.join()}`}
                           @beforeinput=${e => e.preventDefault()}
                           @focus=${e => e.target.select()} @paste=${this.paste}>
                    <label for="zn-profile">Copy or paste public radio settings</label>
                </div>
                <button class="mui-btn mui-btn--primary" ?disabled=${this.draft.join() === next.join()}>Save radio</button>
                ${saved ? html`<button type="button" class="mui-btn mui-btn--danger"
                    @click=${() => this.persist(null)}>Reset radio only</button>` : ''}
            </form>
        `
    }

    edit(index, value) {
        const values = [...this.draft]
        values[index] = value
        this.draft = values
    }

    paste(e) {
        e.preventDefault()
        const text = e.clipboardData.getData('text').trim()
        const {min, max} = this.radio
        const values = text.split(':')[1]?.split(',').map(Number)
        if (!text.startsWith(`${min}-${max}:`) || !/^\d+-\d+:\d{1,2}(,\d{1,4}){6}$/.test(text) ||
            !channels.includes(values[0])) {
            showAlert('error', 'Cannot paste settings', 'Copy the complete public profile from a module with the same grid.')
            return
        }
        this.draft = values
    }

    save(e) {
        e.preventDefault()
        this.persist(this.draft.map(Number))
    }

    persist(saved) {
        const changes = {'flash-discriminator': elrsState.options['flash-discriminator'], 'zn-radio': saved ?? 'reset'}
        saveJSONWithReboot('Radio settings saved', 'Radio settings rejected', '/options.json', changes, () => {
            this.radio.saved = saved
            this.draft = saved ?? this.radio.defaults
            return 'Reboot to apply. Make sure the other module matches before using the link.'
        })
    }
}
