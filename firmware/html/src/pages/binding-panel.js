import {html, LitElement} from "lit"
import {customElement, query, state} from "lit/decorators.js"
import {elrsState, saveConfig, saveOptions} from "../utils/state.js"
import {calcMD5} from "../utils/md5.js"

@customElement('binding-panel')
class BindingPanel extends LitElement {
    @query('#phrase') accessor phrase
    @query('#airkey') accessor airkey
    @query('#wifipass') accessor wifipass

    @state() accessor bindType = 0
    @state() accessor uidData = {}

    originalUIDType = ''

    constructor() {
        super()
        this._submitOptions = this._submitOptions.bind(this)

        this.bindType = elrsState.config.vbind
        this.originalUIDType = (elrsState.settings && elrsState.settings.uidtype) ? elrsState.settings.uidtype : ''
        this._updateUIDType(this.originalUIDType)
    }

    createRenderRoot() {
        return this
    }

    render() {
        return html`
            <div class="mui-panel mui--text-title">Binding</div>
            <div class="mui-panel">
                <form class="mui-form">
                    <!-- FEATURE:NOT IS_TX -->
                    <div class="mui-select">
                        <select @change="${(e) => {
                            this.bindType = parseInt(e.target.value)
                            if (this.bindType === 1) this._updateUIDType(this.originalUIDType)
                        }}" .value="${this.bindType}" >
                            <option value="0">Persistent (Default) - Bind information is stored across reboots
                            </option>
                            <option value="1">Volatile - Never store bind information across reboots</option>
                            <option value="2">Returnable - Unbinding a receiver reverts to flashed binding phrase
                            </option>
                            <option value="3">Administered - Binding information can only be edited through web UI
                            </option>
                        </select>
                        <label>Binding storage</label>
                    </div>
                    <!-- /FEATURE:NOT IS_TX -->
                    ${this.bindType !== 1 ? html`
                        <div>
                            Enter a new binding phrase to replace the current binding information.
                            This will persist across reboots, but <b>will be reset</b> if the firmware is flashed with a
                            binding phrase.
                            Leave the field blank to keep the existing binding. You can also enter a UID as six
                            comma-separated numbers. The device stores binding data locally; hiding it in the
                            WebUI does not protect it against physical access.
                            <br/><br/>
                            <div class="mui-textfield">
                                <input type="password" autocomplete="new-password" id="phrase" placeholder="Binding Phrase"
                                       @input="${this._updateBindingPhrase}"/>
                                <label for="phrase">Binding Phrase</label>
                            </div>
                            <div class="mui-textfield">
                                <input type="password" autocomplete="new-password" id="airkey" placeholder="32 hex"
                                       @input="${() => this.requestUpdate()}"/>
                                <label for="airkey">Air key</label>
                            </div>
                            <div class="mui-textfield">
                                <input type="password" autocomplete="new-password" id="wifipass" placeholder="8–32"
                                       @input="${() => this.requestUpdate()}"/>
                                <label for="wifipass">Wi-Fi password</label>
                            </div>
                        </div>
                        <span class="badge" id="uid-type"
                              style="background-color: ${this.uidData.bg}; color: ${this.uidData.fg}">${this.uidData.uidtype}</span>
                    ` : ''}
                    <button class="mui-btn mui-btn--primary"
                            ?disabled=${!this.checkChanged()}
                            @click="${this._submitOptions}">Save
                    </button>
                </form>
            </div>
        `
    }

    _isValidUidByte(s) {
        let f = parseFloat(s)
        return !isNaN(f) && isFinite(s) && Number.isInteger(f) && f >= 0 && f < 256
    }

    _uidBytesFromText(text) {
        // If text is 4-6 numbers separated with [commas]/[spaces] use as a literal UID
        // This is a strict parser to not just extract numbers from text, but only accept if text is only UID bytes
        if (/^[0-9, ]+$/.test(text)) {
            let asArray = text.split(',').filter(this._isValidUidByte).map(Number)
            if (asArray.length >= 4 && asArray.length <= 6) {
                while (asArray.length < 6)
                    asArray.unshift(0)
                return asArray
            }
        }

        const bindingPhraseFull = `-DMY_BINDING_PHRASE="${text}"`
        const bindingPhraseHashed = calcMD5(bindingPhraseFull)
        return [...bindingPhraseHashed.subarray(0, 6)]
    }

    _updateBindingPhrase(e) {
        this._updateUIDType(e.target.value.trim() ? 'Modified' : this.originalUIDType)
    }

    #UID_CONFIG = {
        // --- Specific Named Types ---
        'Flashed': { bg: '#1976D2', fg: 'white', desc: 'The binding UID was generated from a binding phrase set at flash time' },
        'Overridden': { bg: '#689F38', fg: 'black', desc: 'The binding UID has been generated from a binding phrase previously entered into the "binding phrase" field above' },
        'Modified': { bg: '#7c00d5', fg: 'white', desc: 'The binding UID has been modified, but not yet saved' },
        'Volatile': { bg: '#FFA000', fg: 'white', desc: 'The binding UID will be cleared on boot' },
        'Loaned': { bg: '#FFA000', fg: 'white', desc: 'This receiver is on loan and can be returned using Lua or three-plug' },

        // --- Special Case (Fallback 1) ---
        'DEFAULT_NOT_SET': { bg: '#D50000', fg: 'white', uidtype: 'Not set', desc: 'Using autogenerated binding UID' },

        'Not Bound': { bg: '#FFA000', fg: 'white', desc: 'This receiver is unbound and will boot to binding mode' },
        'Bound': { bg: '#1976D2', fg: 'white', desc: 'This receiver is bound and will boot waiting for connection' },
        'Saved': { bg: '#689F38', fg: 'white', desc: 'Binding storage updated. Reboot to apply.' }
    }

    _updateUIDType(uidtype) {
        let config

        if (!uidtype || uidtype.startsWith('Not set')) {
            config = this.#UID_CONFIG.DEFAULT_NOT_SET
        }
        else {
            config = this.#UID_CONFIG[uidtype] || this.#UID_CONFIG.DEFAULT_NOT_SET
        }

        this.uidData = {
            uidtype: config.uidtype || uidtype,
            bg: config.bg,
            fg: config.fg,
            desc: config.desc
        }
    }

    _submitOptions(e) {
        e.stopPropagation()
        e.preventDefault()

        const text = this.bindType === 1 ? '' : this.phrase.value.trim()
        const airText = this.airkey ? this.airkey.value.trim() : ''
        const wifiText = this.wifipass ? this.wifipass.value.trim() : ''
        if (airText && !/^[0-9a-fA-F]{32}$/.test(airText))
            return
        if (wifiText && (wifiText.length < 8 || wifiText.length > 32))
            return
        const changes = text ? {uid: this._uidBytesFromText(text)} : {}
        if (airText) {
            const airKey = []
            for (let i = 0; i < 32; i += 2)
                airKey.push(parseInt(airText.substr(i, 2), 16))
            changes['air-key'] = airKey
        }
        if (wifiText)
            changes['wifi-ap'] = wifiText
        const saved = (status) => {
            this.originalUIDType = status
            elrsState.settings.uidtype = status
            if (this.phrase) this.phrase.value = ''
            this._updateUIDType(status)
            this.requestUpdate()
        }
        // FEATURE:IS_TX
        if (text) saveOptions(changes, () => saved('Overridden'))
        // /FEATURE:IS_TX
        // FEATURE:NOT IS_TX
        changes.vbind = this.bindType
        saveConfig(changes, () => saved(this.bindType === 1 ? 'Volatile' : 'Saved'))
        // /FEATURE:NOT IS_TX
    }

    checkChanged() {
        const air = this.airkey && this.airkey.value.trim()
        const wifi = this.wifipass && this.wifipass.value.trim()
        return this.bindType !== elrsState.config.vbind || this.uidData.uidtype === 'Modified' || !!air || !!wifi
    }

}
